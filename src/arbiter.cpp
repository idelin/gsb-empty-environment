#include "teap/arbiter.hpp"

#include <algorithm>

namespace teap {

namespace {

bool same_nonce(const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>& left,
                const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>& right) noexcept {
    return std::equal(left.begin(), left.end(), right.begin());
}

BindingLevel server_level_for_policy(BindingRequirement requirement) {
    if (requirement == BindingRequirement::Any) {
        return BindingLevel::EmskAndMsk;
    }
    return static_cast<BindingLevel>(static_cast<std::uint8_t>(requirement));
}

} // namespace

TeapArbiter::TeapArbiter(SessionOuterContext context, ArbiterConfig config)
    : outer_(std::move(context)), config_(std::move(config)),
      deriver_(outer_.seed_s_imck0, outer_.hmac) {
    config_.binding.teap_version = TEAP_VERSION_1;
    config_.binding.expected_received_version = outer_.negotiated_version;
    config_.binding.expected_subtype = BindingSubType::Response;
}

void TeapArbiter::reset() {
    completed_rounds_ = 0;
    pending_ = false;
    pending_round_ = 0;
    pending_nonce_.fill(0);
    pending_keys_ = CompoundKeys{};
    used_nonces_.clear();
    session_complete_ = false;
    failed_ = false;
    deriver_ = CompoundKeyDeriver(outer_.seed_s_imck0, outer_.hmac);
}

BindingBufferContext TeapArbiter::binding_context() const {
    BindingBufferContext context;
    context.eap_type = outer_.first_eap_type;
    context.include_eap_type = true;
    context.server_outer_tlvs = ByteView(outer_.server_outer_tlvs);
    context.peer_outer_tlvs = ByteView(outer_.peer_outer_tlvs);
    return context;
}

bool TeapArbiter::nonce_used(
    const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>& nonce) const {
    return std::any_of(used_nonces_.begin(), used_nonces_.end(),
                        [&](const auto& stored) { return same_nonce(stored, nonce); });
}

Status TeapArbiter::begin_round(const RoundKeyMaterial& keys, ByteView nonce,
                                 RoundChallenge& challenge) {
    if (failed_) {
        return Status::failure(ErrorCode::InvalidState, "arbiter is in failed state");
    }
    if (session_complete_) {
        return Status::failure(ErrorCode::InvalidState, "TEAP session is already complete");
    }
    if (pending_) {
        return Status::failure(ErrorCode::InvalidState,
                               "previous round is awaiting peer Crypto-Binding response");
    }
    if (completed_rounds_ >= config_.max_rounds) {
        return Status::failure(ErrorCode::InvalidState, "maximum TEAP inner rounds exceeded");
    }
    if (nonce.size() != CRYPTO_BINDING_NONCE_LENGTH) {
        return Status::failure(ErrorCode::InvalidArgument, "challenge nonce must be 32 octets");
    }

    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> challenge_nonce{};
    std::copy(nonce.data(), nonce.data() + nonce.size(), challenge_nonce.begin());
    if (nonce_used(challenge_nonce)) {
        return Status::failure(ErrorCode::NonceReplay, "challenge nonce was already used");
    }

    CompoundKeys keys_for_round;
    Status key_status = deriver_.advance(keys, keys_for_round);
    if (!key_status.ok()) {
        fail();
        return key_status;
    }

    const Bytes intermediate = encode_tlv(
        static_cast<std::uint16_t>(TlvType::IntermediateResult),
        encode_result_status(ResultStatus::Success), true);

    CryptoBindingBuildParams binding_params;
    binding_params.version = TEAP_VERSION_1;
    binding_params.received_version = outer_.negotiated_version;
    binding_params.subtype = BindingSubType::Request;
    binding_params.level = server_level_for_policy(config_.binding.requirement);
    binding_params.nonce = challenge_nonce;
    binding_params.keys = &keys_for_round;
    binding_params.context = binding_context();
    binding_params.hmac = outer_.hmac;

    TlvRecord server_binding;
    Status binding_status = build_crypto_binding_tlv(binding_params, server_binding);
    if (!binding_status.ok()) {
        fail();
        return binding_status;
    }

    Bytes server_stream;
    server_stream.reserve(intermediate.size() + server_binding.raw.size());
    server_stream.insert(server_stream.end(), intermediate.begin(), intermediate.end());
    server_stream.insert(server_stream.end(), server_binding.raw.begin(),
                         server_binding.raw.end());

    pending_ = true;
    pending_round_ = completed_rounds_;
    pending_nonce_ = challenge_nonce;
    pending_keys_ = std::move(keys_for_round);

    challenge = RoundChallenge{};
    challenge.round_index = pending_round_;
    challenge.nonce = challenge_nonce;
    challenge.keys = pending_keys_;
    challenge.server_tlv_stream = std::move(server_stream);
    challenge.server_crypto_binding = std::move(server_binding);
    return Status::success();
}

Status TeapArbiter::process_peer_tlv_stream(ByteView tlv_stream,
                                            PeerArbitrationDecision& decision) {
    TlvMessage message;
    TlvParseOptions parse_options;
    Status parse_status = parse_tlv_stream(tlv_stream, message, parse_options);
    if (!parse_status.ok()) {
        fail();
        return parse_status;
    }
    return process_peer_message(message, decision);
}

Status TeapArbiter::process_peer_message(const TlvMessage& message,
                                         PeerArbitrationDecision& decision) {
    decision = PeerArbitrationDecision{};

    if (failed_) {
        return Status::failure(ErrorCode::InvalidState, "arbiter is in failed state");
    }

    std::vector<const TlvRecord*> bindings =
        message.find_all(static_cast<std::uint16_t>(TlvType::CryptoBinding));
    if (bindings.empty()) {
        fail();
        return Status::failure(ErrorCode::MissingCryptoBinding,
                               "peer message lacks Crypto-Binding TLV");
    }
    if (bindings.size() != 1) {
        fail();
        return Status::failure(ErrorCode::InvalidCryptoBindingLength,
                               "peer message contains multiple Crypto-Binding TLVs");
    }

    CryptoBinding binding;
    Status parse_status = parse_crypto_binding(*bindings.front(), binding);
    if (!parse_status.ok()) {
        fail();
        return parse_status;
    }

    if (nonce_used(binding.nonce)) {
        fail();
        return Status::failure(ErrorCode::NonceReplay,
                               "Crypto-Binding nonce has already been accepted");
    }
    if (!pending_) {
        fail();
        return Status::failure(ErrorCode::InvalidState,
                               "peer Crypto-Binding has no pending server challenge");
    }

    BindingVerificationResult verification;
    Status verify_status = verify_crypto_binding(
        binding, ByteView(pending_nonce_), pending_keys_, binding_context(),
        config_.binding, outer_.hmac, verification);
    if (!verify_status.ok()) {
        fail();
        return verify_status;
    }

    const TlvRecord* intermediate =
        message.find(static_cast<std::uint16_t>(TlvType::IntermediateResult));
    if (config_.require_intermediate_result_success && intermediate == nullptr) {
        fail();
        return Status::failure(ErrorCode::MissingIntermediateResult,
                               "peer message lacks Intermediate-Result TLV");
    }

    ResultStatus intermediate_status = ResultStatus::Success;
    if (intermediate != nullptr) {
        Status result_status = decode_result_status(*intermediate, intermediate_status);
        if (!result_status.ok()) {
            fail();
            return result_status;
        }
        if (intermediate_status != ResultStatus::Success) {
            fail();
            decision.terminal_failure = true;
            decision.peer_result = ResultStatus::Failure;
            decision.binding = verification;
            return Status::failure(ErrorCode::IntermediateResultFailed,
                                   "peer Intermediate-Result indicates failure");
        }
    }

    const TlvRecord* final_result =
        message.find(static_cast<std::uint16_t>(TlvType::Result));
    ResultStatus final_status = ResultStatus::Success;
    if (final_result != nullptr) {
        Status result_status = decode_result_status(*final_result, final_status);
        if (!result_status.ok()) {
            fail();
            return result_status;
        }
        if (final_status != ResultStatus::Success) {
            fail();
            decision.terminal_failure = true;
            decision.peer_result = ResultStatus::Failure;
            decision.binding = verification;
            return Status::failure(ErrorCode::IntermediateResultFailed,
                                   "protected Result TLV indicates failure");
        }
        session_complete_ = true;
    }

    used_nonces_.push_back(binding.nonce);
    pending_ = false;
    ++completed_rounds_;

    decision.round_index = pending_round_;
    decision.completed_rounds = completed_rounds_;
    decision.round_completed = true;
    decision.terminal_success = session_complete_;
    decision.peer_result = final_status;
    decision.binding = verification;
    return Status::success();
}

} // namespace teap
