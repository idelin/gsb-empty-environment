#include "spnego/spnego.hpp"

#include <exception>
#include <string>
#include <utility>

namespace spnego {

namespace {

MechanismTokenResult invokeProcessToken(const MechanismBinding& mechanism, const Bytes& token) {
    if (!mechanism.handlers.process_token) {
        return MechanismTokenResult{MechanismStep::Failed, Bytes{},
                                    "ProcessToken callback is not registered"};
    }
    try {
        return mechanism.handlers.process_token(token);
    } catch (const std::exception& error) {
        return MechanismTokenResult{MechanismStep::Failed, Bytes{}, error.what()};
    }
}

MechanismMicResult invokeGetMic(const MechanismBinding& mechanism, const Bytes& message) {
    if (!mechanism.handlers.get_mic) {
        return MechanismMicResult{false, Bytes{}, "GetMIC callback is not registered"};
    }
    try {
        return mechanism.handlers.get_mic(message);
    } catch (const std::exception& error) {
        return MechanismMicResult{false, Bytes{}, error.what()};
    }
}

MechanismVerifyResult invokeVerifyMic(const MechanismBinding& mechanism, const Bytes& message,
                                     const Bytes& mic) {
    if (!mechanism.handlers.verify_mic) {
        return MechanismVerifyResult{false, "VerifyMIC callback is not registered"};
    }
    try {
        return mechanism.handlers.verify_mic(message, mic);
    } catch (const std::exception& error) {
        return MechanismVerifyResult{false, error.what()};
    }
}

} // namespace

SpnegoAcceptor::SpnegoAcceptor(NegotiationPolicy policy, MechanismRegistry registry)
    : policy_(std::move(policy)), registry_(std::move(registry)) {
    diagnostics_.recordEvent("SPNEGO acceptor created");
}

bool SpnegoAcceptor::completed() const noexcept {
    return phase_ == Phase::Completed;
}

bool SpnegoAcceptor::failed() const noexcept {
    return phase_ == Phase::Failed;
}

const NegotiationDiagnostics& SpnegoAcceptor::diagnostics() const noexcept {
    return diagnostics_;
}

const std::optional<Oid>& SpnegoAcceptor::selectedMechanism() const noexcept {
    return selected_mechanism_;
}

const MechanismBinding* SpnegoAcceptor::selectedBinding() const {
    if (!selected_mechanism_.has_value()) {
        return nullptr;
    }
    return registry_.find(*selected_mechanism_);
}

SpnegoResult SpnegoAcceptor::fail(SpnegoStatus status, SpnegoErrorCode code,
                                  std::string message, std::size_t offset, Bytes reply) {
    phase_ = Phase::Failed;
    diagnostics_.completed = false;
    diagnostics_.error = Diagnostic{"SpnegoAcceptor", code, std::move(message), offset};

    SpnegoResult result;
    result.status = status;
    result.token = std::move(reply);
    result.diagnostics = diagnostics_;
    return result;
}

Bytes SpnegoAcceptor::buildResponse(NegState state, const Oid* supported_mech,
                                     const Bytes* response_token,
                                     const Bytes* mech_list_mic) const {
    std::optional<Oid> supported;
    if (supported_mech != nullptr) {
        supported = *supported_mech;
    }
    std::optional<Bytes> token;
    if (response_token != nullptr) {
        token = *response_token;
    }
    std::optional<Bytes> mic;
    if (mech_list_mic != nullptr) {
        mic = *mech_list_mic;
    }
    return encodeNegTokenRespWire(std::optional<NegState>(state), supported, token, mic);
}

bool SpnegoAcceptor::micRequiredAtGate() const {
    const MechanismBinding* binding = selectedBinding();
    if (binding == nullptr || !policy_.strict_mech_list_mic) {
        return false;
    }

    const bool protected_by_capability_or_fallback =
        binding->handlers.supports_mic || !selected_is_client_first_;
    const bool single_mechanism_one_round_exception =
        policy_.allow_single_mechanism_without_mic && offered_mechanisms_.size() == 1 &&
        selected_is_client_first_ && !initial_continuation_seen_ &&
        client_token_rounds_ == 0;

    return protected_by_capability_or_fallback && !single_mechanism_one_round_exception;
}

SpnegoResult SpnegoAcceptor::process(const Bytes& token) {
    if (phase_ == Phase::Completed) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "acceptor has already completed");
    }
    if (phase_ == Phase::Failed) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "acceptor is in a terminal failed state");
    }
    if (token.size() > policy_.max_message_bytes) {
        return fail(SpnegoStatus::MalformedMessage, SpnegoErrorCode::InvalidWireSize,
                    "SPNEGO message exceeds configured maximum size", token.size());
    }

    ParseResult parsed = tryParseSpnegoToken(token);
    if (!parsed.ok) {
        const SpnegoStatus status =
            parsed.diagnostic.code == SpnegoErrorCode::DuplicateContextTag ||
            parsed.diagnostic.code == SpnegoErrorCode::ContextTagOrder ||
            parsed.diagnostic.code == SpnegoErrorCode::NonMinimalLength ||
            parsed.diagnostic.code == SpnegoErrorCode::IndefiniteLengthEncoding
                ? SpnegoStatus::MalformedMessage
                : SpnegoStatus::MalformedMessage;
        return fail(status, parsed.diagnostic.code, parsed.diagnostic.message,
                    parsed.diagnostic.offset);
    }

    try {
        if (phase_ == Phase::AwaitInit) {
            if (parsed.token.kind != ParsedToken::Kind::Init) {
                return fail(SpnegoStatus::ProtocolError,
                            SpnegoErrorCode::UnexpectedTokenKind,
                            "first acceptor input must be a NegTokenInit");
            }
            return handleInit(parsed.token);
        }

        if (parsed.token.kind != ParsedToken::Kind::Response) {
            return fail(SpnegoStatus::ProtocolError,
                        SpnegoErrorCode::UnexpectedTokenKind,
                        "subsequent acceptor input must be a NegTokenResp");
        }
        return handleClientResponse(parsed.token.response);
    } catch (const SpnegoParseError& error) {
        return fail(SpnegoStatus::MalformedMessage, error.code, error.what(), error.offset);
    } catch (const std::exception& error) {
        return fail(SpnegoStatus::Failed, SpnegoErrorCode::CallbackFailed, error.what());
    }
}

SpnegoResult SpnegoAcceptor::handleInit(const ParsedToken& parsed) {
    const NegTokenInit& init = parsed.init;
    diagnostics_.offered_mechs = init.mech_types;
    offered_mechanisms_ = init.mech_types;
    original_mech_types_der_ = init.mech_types_tlv;
    diagnostics_.recordEvent("received NegTokenInit with " +
                            std::to_string(init.mech_types.size()) + " mechanism(s)");

    const MechanismBinding* selected = nullptr;
    if (!policy_.acceptor_preferences.empty()) {
        for (const Oid& preference : policy_.acceptor_preferences) {
            if (oidListContains(offered_mechanisms_, preference)) {
                selected = registry_.find(preference);
                if (selected != nullptr) {
                    break;
                }
            }
        }
    } else {
        for (const Oid& offered : offered_mechanisms_) {
            selected = registry_.find(offered);
            if (selected != nullptr) {
                break;
            }
        }
    }

    if (selected == nullptr) {
        return fail(SpnegoStatus::ProtocolError,
                    SpnegoErrorCode::PolicySelectionFailed,
                    "no offered mechanism is allowed by policy and has injected callbacks");
    }

    selected_mechanism_ = selected->oid;
    diagnostics_.selected_mech = selected->oid;
    selected_is_client_first_ = selected->oid == offered_mechanisms_.front();
    diagnostics_.optimistic_token_present = init.mech_token.has_value();

    Bytes mechanism_output;
    bool mechanism_complete = false;

    if (init.mech_token.has_value() && policy_.allow_optimistic_mech_token) {
        if (selected_is_client_first_) {
            MechanismTokenResult result = invokeProcessToken(*selected, *init.mech_token);
            if (result.step == MechanismStep::Failed) {
                return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                            "selected mechanism ProcessToken rejected the optimistic token: " +
                                result.error);
            }
            mechanism_output = std::move(result.output);
            mechanism_complete = result.step == MechanismStep::Complete;
            mechanism_complete_ = mechanism_complete;
            initial_continuation_seen_ = result.step == MechanismStep::Continue;
            diagnostics_.recordEvent("processed optimistic mechToken for client-preferred mechanism");
        } else {
            diagnostics_.optimistic_token_ignored = true;
            diagnostics_.recordEvent(
                "ignored optimistic mechToken because policy selected a non-first mechanism");
        }
    } else if (init.mech_token.has_value()) {
        diagnostics_.optimistic_token_ignored = true;
        diagnostics_.recordEvent("ignored optimistic mechToken because policy disabled it");
    }

    mic_required_ = micRequiredAtGate();
    diagnostics_.mic_required = mic_required_;

    if (mechanism_complete && !mic_required_) {
        Bytes reply = buildResponse(NegState::AcceptCompleted, &selected->oid,
                                    mechanism_output.empty() ? nullptr : &mechanism_output,
                                    nullptr);
        phase_ = Phase::Completed;
        diagnostics_.completed = true;
        diagnostics_.recordEvent("completed single-mechanism one-round negotiation without MIC");
        SpnegoResult result;
        result.status = SpnegoStatus::Completed;
        result.token = std::move(reply);
        result.diagnostics = diagnostics_;
        return result;
    }

    const NegState reply_state =
        (mic_required_ && mechanism_complete) ? NegState::RequestMic : NegState::AcceptIncomplete;
    phase_ = (mic_required_ && mechanism_complete) ? Phase::AwaitClientMic
                                                  : Phase::AwaitClientToken;
    Bytes reply = buildResponse(reply_state, &selected->oid,
                                mechanism_output.empty() ? nullptr : &mechanism_output, nullptr);
    diagnostics_.recordEvent(mic_required_ ? "requested mandatory mechListMIC"
                                           : "continued mechanism token exchange");

    SpnegoResult result;
    result.status = SpnegoStatus::NeedMore;
    result.token = std::move(reply);
    result.diagnostics = diagnostics_;
    return result;
}

SpnegoResult SpnegoAcceptor::handleClientResponse(const NegTokenResp& response) {
    if (response.supported_mech.has_value() && selected_mechanism_.has_value() &&
        *response.supported_mech != *selected_mechanism_) {
        return fail(SpnegoStatus::DowngradeOrMicFailure,
                    SpnegoErrorCode::ContradictorySupportedMech,
                    "client NegTokenResp supportedMech contradicts the acceptor-selected mechanism");
    }

    const MechanismBinding* binding = selectedBinding();
    if (binding == nullptr) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "acceptor has no selected mechanism");
    }

    Bytes mechanism_output;
    if (response.response_token.has_value()) {
        MechanismTokenResult result = invokeProcessToken(*binding, *response.response_token);
        if (result.step == MechanismStep::Failed) {
            return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                        "selected mechanism ProcessToken failed: " + result.error);
        }
        mechanism_output = std::move(result.output);
        ++client_token_rounds_;
        mechanism_complete_ = result.step == MechanismStep::Complete;
        diagnostics_.response_rounds = client_token_rounds_;
    }

    mic_required_ = micRequiredAtGate();
    diagnostics_.mic_required = mic_required_;

    if (mic_required_ && mechanism_complete_) {
        if (!response.mech_list_mic.has_value()) {
            return fail(SpnegoStatus::DowngradeOrMicFailure,
                        SpnegoErrorCode::MissingMechListMic,
                        "mandatory mechListMIC is missing at the completion gate");
        }

        MechanismVerifyResult verification = invokeVerifyMic(
            *binding, original_mech_types_der_, *response.mech_list_mic);
        if (!verification.ok) {
            return fail(SpnegoStatus::DowngradeOrMicFailure,
                        SpnegoErrorCode::MicVerificationFailed,
                        "mechListMIC verification failed over the exact original mechTypes DER bytes");
        }

        diagnostics_.mic_verified = true;
        diagnostics_.recordEvent("verified mechListMIC over preserved mechTypes DER");
        Bytes reply = buildResponse(NegState::AcceptCompleted, nullptr,
                                    mechanism_output.empty() ? nullptr : &mechanism_output,
                                    nullptr);
        phase_ = Phase::Completed;
        diagnostics_.completed = true;
        SpnegoResult result;
        result.status = SpnegoStatus::Completed;
        result.token = std::move(reply);
        result.diagnostics = diagnostics_;
        return result;
    }

    if (mechanism_complete_ && !mic_required_) {
        Bytes reply = buildResponse(NegState::AcceptCompleted, nullptr,
                                    mechanism_output.empty() ? nullptr : &mechanism_output,
                                    nullptr);
        phase_ = Phase::Completed;
        diagnostics_.completed = true;
        diagnostics_.recordEvent("completed negotiation after mechanism context establishment");
        SpnegoResult result;
        result.status = SpnegoStatus::Completed;
        result.token = std::move(reply);
        result.diagnostics = diagnostics_;
        return result;
    }

    Bytes reply = buildResponse(NegState::AcceptIncomplete, nullptr,
                                mechanism_output.empty() ? nullptr : &mechanism_output, nullptr);
    phase_ = Phase::AwaitClientToken;
    SpnegoResult result;
    result.status = SpnegoStatus::NeedMore;
    result.token = std::move(reply);
    result.diagnostics = diagnostics_;
    return result;
}

SpnegoInitiator::SpnegoInitiator(InitiatorConfig config, MechanismRegistry registry)
    : config_(std::move(config)), registry_(std::move(registry)) {
    diagnostics_.recordEvent("SPNEGO initiator created");
}

bool SpnegoInitiator::completed() const noexcept {
    return phase_ == Phase::Completed;
}

bool SpnegoInitiator::failed() const noexcept {
    return phase_ == Phase::Failed;
}

const NegotiationDiagnostics& SpnegoInitiator::diagnostics() const noexcept {
    return diagnostics_;
}

const std::optional<Oid>& SpnegoInitiator::selectedMechanism() const noexcept {
    return selected_mechanism_;
}

const Bytes& SpnegoInitiator::originalMechTypesDer() const noexcept {
    return original_mech_types_der_;
}

const MechanismBinding* SpnegoInitiator::selectedBinding() const {
    if (!selected_mechanism_.has_value()) {
        return nullptr;
    }
    return registry_.find(*selected_mechanism_);
}

SpnegoResult SpnegoInitiator::fail(SpnegoStatus status, SpnegoErrorCode code,
                                   std::string message, std::size_t offset) {
    phase_ = Phase::Failed;
    diagnostics_.completed = false;
    diagnostics_.error = Diagnostic{"SpnegoInitiator", code, std::move(message), offset};

    SpnegoResult result;
    result.status = status;
    result.diagnostics = diagnostics_;
    return result;
}

SpnegoResult SpnegoInitiator::start() {
    if (phase_ != Phase::Created) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "initiator start can only be called once");
    }
    if (config_.offered_mechanisms.empty()) {
        return fail(SpnegoStatus::InvalidConfiguration, SpnegoErrorCode::EmptyMechTypes,
                    "InitiatorConfig.offered_mechanisms must be non-empty");
    }
    if (oidListHasDuplicates(config_.offered_mechanisms)) {
        return fail(SpnegoStatus::InvalidConfiguration, SpnegoErrorCode::DuplicateOid,
                    "offered mechanism list contains duplicate OIDs");
    }

    try {
        original_mech_types_der_ = encodeMechTypeListTlv(config_.offered_mechanisms);
    } catch (const SpnegoParseError& error) {
        return fail(SpnegoStatus::MalformedMessage, error.code, error.what(), error.offset);
    }

    diagnostics_.offered_mechs = config_.offered_mechanisms;
    const Oid& preferred = config_.offered_mechanisms.front();
    const MechanismBinding* preferred_binding = registry_.find(preferred);

    Bytes optimistic_token;
    if (config_.include_optimistic_token) {
        if (preferred_binding == nullptr) {
            return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::UnknownMechanism,
                        "no injected mechanism callback for client-preferred OID " +
                            preferred.dotted);
        }
        MechanismTokenResult result = invokeProcessToken(*preferred_binding, Bytes{});
        if (result.step == MechanismStep::Failed) {
            return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                        "preferred mechanism failed to generate optimistic token: " + result.error);
        }
        optimistic_token = std::move(result.output);
        optimistic_sent_ = true;
        mechanism_complete_ = result.step == MechanismStep::Complete;
        diagnostics_.optimistic_token_present = !optimistic_token.empty();
        diagnostics_.recordEvent("generated optimistic token for client-preferred mechanism");
    }

    Bytes wire;
    try {
        std::optional<Bytes> token = optimistic_token.empty()
                                         ? std::nullopt
                                         : std::optional<Bytes>(optimistic_token);
        wire = encodeNegTokenInitWire(config_.offered_mechanisms, token, std::nullopt,
                                      std::nullopt, true);
    } catch (const SpnegoParseError& error) {
        return fail(SpnegoStatus::MalformedMessage, error.code, error.what(), error.offset);
    }

    phase_ = Phase::AwaitFirstResponse;
    diagnostics_.recordEvent("encoded strict DER NegTokenInit and GSS-API wrapper");

    SpnegoResult result;
    result.status = SpnegoStatus::NeedMore;
    result.token = std::move(wire);
    result.diagnostics = diagnostics_;
    return result;
}

SpnegoResult SpnegoInitiator::process(const Bytes& server_token) {
    if (phase_ == Phase::Completed) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "initiator has already completed");
    }
    if (phase_ == Phase::Failed) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "initiator is in a terminal failed state");
    }
    if (phase_ != Phase::AwaitFirstResponse && phase_ != Phase::AwaitServerResponse) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "initiator must call start before processing a server token");
    }
    if (server_token.size() > config_.max_message_bytes) {
        return fail(SpnegoStatus::MalformedMessage, SpnegoErrorCode::InvalidWireSize,
                    "SPNEGO message exceeds configured maximum size", server_token.size());
    }

    ParseResult parsed = tryParseSpnegoToken(server_token);
    if (!parsed.ok) {
        return fail(SpnegoStatus::MalformedMessage, parsed.diagnostic.code,
                    parsed.diagnostic.message, parsed.diagnostic.offset);
    }
    if (parsed.token.kind != ParsedToken::Kind::Response) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::UnexpectedTokenKind,
                    "initiator expects a [1] NegTokenResp from the server");
    }

    try {
        return handleResponse(parsed.token.response);
    } catch (const SpnegoParseError& error) {
        return fail(SpnegoStatus::MalformedMessage, error.code, error.what(), error.offset);
    } catch (const std::exception& error) {
        return fail(SpnegoStatus::Failed, SpnegoErrorCode::CallbackFailed, error.what());
    }
}

bool SpnegoInitiator::micRequiredForOutgoing() const {
    const MechanismBinding* binding = selectedBinding();
    if (binding == nullptr || !config_.strict_mech_list_mic ||
        !selected_mechanism_.has_value()) {
        return false;
    }

    const bool selected_not_client_first =
        *selected_mechanism_ != config_.offered_mechanisms.front();
    const bool protected_rule =
        binding->handlers.supports_mic || selected_not_client_first;
    const bool single_mechanism_one_round_exception =
        config_.allow_single_mechanism_without_mic && config_.offered_mechanisms.size() == 1 &&
        !selected_not_client_first && !additional_mechanism_round_seen_;

    return protected_rule && !single_mechanism_one_round_exception;
}

SpnegoResult SpnegoInitiator::handleResponse(const NegTokenResp& response) {
    ++server_response_rounds_;
    diagnostics_.response_rounds = server_response_rounds_;
    const bool first_response = server_response_rounds_ == 1;

    if (response.neg_state == NegState::Reject) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::PeerRejected,
                    "server returned negState=reject");
    }

    if (response.supported_mech.has_value()) {
        if (!selected_mechanism_.has_value()) {
            selected_mechanism_ = *response.supported_mech;
            diagnostics_.selected_mech = selected_mechanism_;
            if (registry_.find(*selected_mechanism_) == nullptr) {
                return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::UnknownMechanism,
                            "server selected an unregistered mechanism OID " +
                                selected_mechanism_->dotted);
            }
            if (*selected_mechanism_ != config_.offered_mechanisms.front()) {
                renegotiated_ = true;
                diagnostics_.recordEvent(
                    "server selected a non-preferred mechanism; starting its token exchange");
            }
        } else if (*response.supported_mech != *selected_mechanism_) {
            return fail(SpnegoStatus::DowngradeOrMicFailure,
                        SpnegoErrorCode::ContradictorySupportedMech,
                        "server repeated supportedMech with a contradictory OID");
        }
    } else if (first_response) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::MissingRequiredField,
                    "first NegTokenResp must contain supportedMech");
    }

    const MechanismBinding* binding = selectedBinding();
    if (binding == nullptr) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "initiator has no selected mechanism");
    }

    if (response.neg_state == NegState::AcceptCompleted) {
        if (response.response_token.has_value()) {
            MechanismTokenResult result =
                invokeProcessToken(*binding, *response.response_token);
            if (result.step == MechanismStep::Failed) {
                return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                            "selected mechanism ProcessToken failed on final token: " +
                                result.error);
            }
            mechanism_complete_ = result.step == MechanismStep::Complete;
        }

        if (response.mech_list_mic.has_value() && binding->handlers.verify_mic) {
            MechanismVerifyResult verification = invokeVerifyMic(
                *binding, original_mech_types_der_, *response.mech_list_mic);
            if (!verification.ok) {
                return fail(SpnegoStatus::DowngradeOrMicFailure,
                            SpnegoErrorCode::MicVerificationFailed,
                            "inbound mechListMIC failed verification over original mechTypes DER");
            }
            diagnostics_.inbound_mic_verified = true;
        }

        phase_ = Phase::Completed;
        diagnostics_.completed = true;
        diagnostics_.recordEvent("server accept-completed; SPNEGO negotiation completed");
        SpnegoResult result;
        result.status = SpnegoStatus::Completed;
        result.diagnostics = diagnostics_;
        return result;
    }

    Bytes outgoing_token;
    if (response.response_token.has_value()) {
        MechanismTokenResult result = invokeProcessToken(*binding, *response.response_token);
        if (result.step == MechanismStep::Failed) {
            return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                        "selected mechanism ProcessToken failed: " + result.error);
        }
        outgoing_token = std::move(result.output);
        additional_mechanism_round_seen_ = true;
        mechanism_complete_ = result.step == MechanismStep::Complete;
    } else {
        const bool selected_mechanism_already_started =
            optimistic_sent_ && *selected_mechanism_ == config_.offered_mechanisms.front();
        if (!selected_mechanism_already_started) {
            MechanismTokenResult result = invokeProcessToken(*binding, Bytes{});
            if (result.step == MechanismStep::Failed) {
                return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                            "selected mechanism failed to generate its first token: " +
                                result.error);
            }
            outgoing_token = std::move(result.output);
            mechanism_complete_ = result.step == MechanismStep::Complete;
            diagnostics_.recordEvent("started token exchange for server-selected mechanism");
        }
    }

    const bool mic_required = micRequiredForOutgoing();
    diagnostics_.mic_required = mic_required;

    Bytes mic;
    if (mic_required) {
        if (!mechanism_complete_) {
            diagnostics_.recordEvent("MIC deferred until selected mechanism context is complete");
        } else {
            MechanismMicResult mic_result = invokeGetMic(*binding, original_mech_types_der_);
            if (!mic_result.ok) {
                return fail(SpnegoStatus::CallbackError, SpnegoErrorCode::CallbackFailed,
                            "GetMIC failed over preserved mechTypes DER: " + mic_result.error);
            }
            mic = std::move(mic_result.mic);
            diagnostics_.mic_generated = true;
            diagnostics_.recordEvent("generated mechListMIC over original mechTypes DER");
        }
    }

    if (outgoing_token.empty() && mic.empty()) {
        return fail(SpnegoStatus::ProtocolError, SpnegoErrorCode::InvalidState,
                    "NegTokenResp requires a mechanism token or mechListMIC to continue");
    }

    std::optional<Bytes> token_opt;
    if (!outgoing_token.empty()) {
        token_opt = std::move(outgoing_token);
    }
    std::optional<Bytes> mic_opt;
    if (!mic.empty()) {
        mic_opt = std::move(mic);
    }

    Bytes wire = encodeNegTokenRespWire(std::nullopt, std::nullopt, token_opt, mic_opt);
    phase_ = Phase::AwaitServerResponse;
    SpnegoResult result;
    result.status = SpnegoStatus::NeedMore;
    result.token = std::move(wire);
    result.diagnostics = diagnostics_;
    return result;
}

} // namespace spnego
