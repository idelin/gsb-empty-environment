#include "spnego/spnego.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace spnego;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkCondition(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED " << file << ":" << line << " : " << expression << '\n';
    }
}

#define CHECK(condition) checkCondition(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

const Oid KRB5_OID = makeOid(kKerberosV5OidDotted);
const Oid NTLM_OID = makeOid(kNtlmSspOidDotted);
const Oid CUSTOM_FALLBACK_OID = makeOid("1.3.6.1.4.1.99999.1.2");
const Oid ONE_SHOT_OID = makeOid("1.3.6.1.4.1.99999.1.9");

Bytes textBytes(const std::string& value) {
    return Bytes(value.begin(), value.end());
}

std::string textFromBytes(const Bytes& value) {
    return std::string(value.begin(), value.end());
}

Bytes concatBytes(const Bytes& left, const Bytes& right) {
    Bytes result = left;
    result.insert(result.end(), right.begin(), right.end());
    return result;
}

Bytes deterministicMic(const Bytes& message, const std::string& key) {
    std::uint64_t hash = 1469598103934665603ULL;
    auto mix = [&](std::uint8_t octet) {
        hash ^= static_cast<std::uint64_t>(octet);
        hash *= 1099511628211ULL;
    };
    for (std::uint8_t octet : key) {
        mix(octet);
    }
    for (std::uint8_t octet : message) {
        mix(octet);
    }

    Bytes mac;
    mac.reserve(8);
    for (int index = 7; index >= 0; --index) {
        mac.push_back(static_cast<std::uint8_t>((hash >> (static_cast<unsigned>(index) * 8U)) &
                                                0xFFU));
    }
    return mac;
}

struct FakeMech {
    enum class Role { Client, Server };

    Role role = Role::Client;
    std::string label;
    std::string key;
    bool mic_supported = true;
    std::vector<Bytes> received_tokens;
    Bytes last_mic_message;
    Bytes last_verify_message;
    bool last_verify_ok = false;
    int get_mic_calls = 0;
    int verify_mic_calls = 0;

    FakeMech() = default;
    FakeMech(Role requested_role, std::string requested_label, bool mic, std::string mic_key)
        : role(requested_role),
          label(std::move(requested_label)),
          key(std::move(mic_key)),
          mic_supported(mic) {}

    MechanismTokenResult processToken(const Bytes& token) {
        received_tokens.push_back(token);
        const std::string input = textFromBytes(token);

        auto continueWith = [](std::string output) {
            return MechanismTokenResult{MechanismStep::Continue, textBytes(output), ""};
        };
        auto completeWith = [](std::string output) {
            return MechanismTokenResult{MechanismStep::Complete, textBytes(output), ""};
        };

        if (input.empty()) {
            if (role == Role::Server) {
                return continueWith("SERVER-" + label + "-CHALLENGE");
            }
            return continueWith("CLIENT-" + label + "-INIT");
        }
        if (input == "CLIENT-" + label + "-INIT") {
            return continueWith("SERVER-" + label + "-CHALLENGE");
        }
        if (input == "SERVER-" + label + "-CHALLENGE") {
            return completeWith("CLIENT-" + label + "-FINAL");
        }
        if (input == "CLIENT-" + label + "-FINAL") {
            return completeWith("");
        }
        return MechanismTokenResult{MechanismStep::Failed, Bytes{},
                                    "unexpected fake mechanism token: " + input};
    }

    MechanismMicResult getMic(const Bytes& message) {
        ++get_mic_calls;
        last_mic_message = message;
        return MechanismMicResult{true, deterministicMic(message, key), ""};
    }

    MechanismVerifyResult verifyMic(const Bytes& message, const Bytes& mic) {
        ++verify_mic_calls;
        last_verify_message = message;
        last_verify_ok = mic == deterministicMic(message, key);
        return MechanismVerifyResult{last_verify_ok,
                                      last_verify_ok ? "" : "fake MIC mismatch"};
    }
};

MechanismBinding makeFakeBinding(const Oid& oid, const std::string& name, FakeMech* fake) {
    MechanismBinding binding;
    binding.oid = oid;
    binding.display_name = name;
    binding.handlers.supports_mic = fake->mic_supported;
    binding.handlers.process_token = [fake](const Bytes& token) {
        return fake->processToken(token);
    };
    binding.handlers.get_mic = [fake](const Bytes& message) { return fake->getMic(message); };
    binding.handlers.verify_mic = [fake](const Bytes& message, const Bytes& mic) {
        return fake->verifyMic(message, mic);
    };
    return binding;
}

MechanismRegistry makeClientRegistry(FakeMech& krb5, FakeMech& ntlm) {
    MechanismRegistry registry;
    registry.registerMechanism(makeFakeBinding(KRB5_OID, "Kerberos V5 fake", &krb5));
    registry.registerMechanism(makeFakeBinding(NTLM_OID, "NTLMSSP fake", &ntlm));
    return registry;
}

MechanismRegistry makeServerRegistry(FakeMech& krb5, FakeMech& ntlm) {
    MechanismRegistry registry;
    registry.registerMechanism(makeFakeBinding(KRB5_OID, "Kerberos V5 fake", &krb5));
    registry.registerMechanism(makeFakeBinding(NTLM_OID, "NTLMSSP fake", &ntlm));
    return registry;
}

InitiatorConfig dualMechanismConfig() {
    InitiatorConfig config;
    config.offered_mechanisms = {KRB5_OID, NTLM_OID};
    config.include_optimistic_token = true;
    return config;
}

NegotiationPolicy defaultPolicy() {
    return NegotiationPolicy{};
}

NegotiationPolicy ntlmPreferredPolicy() {
    NegotiationPolicy policy;
    policy.acceptor_preferences = {NTLM_OID};
    return policy;
}

struct Rig {
    FakeMech clientKrb5{FakeMech::Role::Client, "KRB5", true, "krb5-mic-key"};
    FakeMech clientNtlm{FakeMech::Role::Client, "NTLM", true, "ntlm-mic-key"};
    FakeMech serverKrb5{FakeMech::Role::Server, "KRB5", true, "krb5-mic-key"};
    FakeMech serverNtlm{FakeMech::Role::Server, "NTLM", true, "ntlm-mic-key"};
    NegotiationPolicy policy;
    InitiatorConfig config;
    MechanismRegistry clientRegistry;
    MechanismRegistry serverRegistry;
    SpnegoInitiator initiator;
    SpnegoAcceptor acceptor;
    Bytes originalListDer;

    Rig(NegotiationPolicy requested_policy, InitiatorConfig requested_config)
        : policy(std::move(requested_policy)),
          config(std::move(requested_config)),
          clientRegistry(makeClientRegistry(clientKrb5, clientNtlm)),
          serverRegistry(makeServerRegistry(serverKrb5, serverNtlm)),
          initiator(config, clientRegistry),
          acceptor(policy, serverRegistry),
          originalListDer(encodeMechTypeListTlv(config.offered_mechanisms)) {}
};

struct DriveResult {
    bool ok = false;
    std::string stage;
    SpnegoStatus acceptor_status = SpnegoStatus::Failed;
    SpnegoStatus initiator_status = SpnegoStatus::Failed;
    SpnegoErrorCode error_code = SpnegoErrorCode::None;
};

DriveResult driveFullExchange(Rig& rig) {
    SpnegoResult start = rig.initiator.start();
    if (start.status != SpnegoStatus::NeedMore || start.token.empty()) {
        return DriveResult{false, "start", start.status, start.status,
                           start.diagnostics.error.code};
    }

    Bytes client_token = start.token;
    for (int round = 0; round < 12; ++round) {
        SpnegoResult acceptor_result = rig.acceptor.process(client_token);
        if (acceptor_result.status == SpnegoStatus::DowngradeOrMicFailure ||
            acceptor_result.status == SpnegoStatus::CallbackError ||
            acceptor_result.status == SpnegoStatus::MalformedMessage ||
            acceptor_result.status == SpnegoStatus::ProtocolError) {
            return DriveResult{false, "acceptor", acceptor_result.status,
                               SpnegoStatus::Failed, acceptor_result.diagnostics.error.code};
        }

        if (acceptor_result.status == SpnegoStatus::Completed) {
            SpnegoResult initiator_result = rig.initiator.process(acceptor_result.token);
            if (initiator_result.status == SpnegoStatus::Completed) {
                return DriveResult{true, "complete", acceptor_result.status,
                                   initiator_result.status, SpnegoErrorCode::None};
            }
            return DriveResult{false, "initiator-final", acceptor_result.status,
                               initiator_result.status,
                               initiator_result.diagnostics.error.code};
        }

        if (acceptor_result.status != SpnegoStatus::NeedMore ||
            acceptor_result.token.empty()) {
            return DriveResult{false, "acceptor-continue", acceptor_result.status,
                               SpnegoStatus::Failed,
                               acceptor_result.diagnostics.error.code};
        }

        SpnegoResult initiator_result = rig.initiator.process(acceptor_result.token);
        if (initiator_result.status == SpnegoStatus::Completed) {
            return DriveResult{true, "initiator-complete-early", acceptor_result.status,
                               initiator_result.status, SpnegoErrorCode::None};
        }
        if (initiator_result.status != SpnegoStatus::NeedMore ||
            initiator_result.token.empty()) {
            return DriveResult{false, "initiator-continue", acceptor_result.status,
                               initiator_result.status,
                               initiator_result.diagnostics.error.code};
        }
        client_token = std::move(initiator_result.token);
    }
    return DriveResult{false, "round-limit", SpnegoStatus::Failed, SpnegoStatus::Failed,
                       SpnegoErrorCode::InvalidState};
}

Bytes wrapInitSequence(const Bytes& init_sequence_tlv) {
    Bytes init_choice = encodeDerTlv(kDerContext0, init_sequence_tlv);
    Bytes gss_content = makeOid(kSpnegoOidDotted).tlv;
    gss_content.insert(gss_content.end(), init_choice.begin(), init_choice.end());
    return encodeDerTlv(kDerTagApplication0, gss_content);
}

Bytes wrapInitWithListTlv(const Bytes& mech_types_tlv) {
    Bytes init_sequence_content = encodeDerTlv(kDerContext0, mech_types_tlv);
    Bytes init_sequence = encodeDerTlv(kDerTagSequence, init_sequence_content);
    return wrapInitSequence(init_sequence);
}

Bytes stripMecheListMic(const Bytes& response_wire) {
    ParseResult parsed = tryParseSpnegoToken(response_wire);
    CHECK(parsed.ok);
    const NegTokenResp& response = parsed.token.response;
    return encodeNegTokenRespWire(response.neg_state, response.supported_mech,
                                  response.response_token, std::nullopt);
}

void testDerCodecRoundTrip() {
    Bytes init_wire = encodeNegTokenInitWire({KRB5_OID, NTLM_OID}, textBytes("optimistic"),
                                             textBytes("init-mic"));
    ParseResult init_parsed = tryParseSpnegoToken(init_wire);
    CHECK(init_parsed.ok);
    CHECK(init_parsed.token.kind == ParsedToken::Kind::Init);
    const NegTokenInit& init = init_parsed.token.init;
    CHECK(init.mech_types.size() == 2U);
    CHECK(init.mech_types[0] == KRB5_OID);
    CHECK(init.mech_types[1] == NTLM_OID);
    CHECK(init.mech_token.has_value());
    CHECK(*init.mech_token == textBytes("optimistic"));
    CHECK(init.mech_list_mic.has_value());
    CHECK(*init.mech_list_mic == textBytes("init-mic"));
    CHECK(init.mech_types_tlv == encodeMechTypeListTlv({KRB5_OID, NTLM_OID}));
    CHECK(init_wire[0] == kDerTagApplication0);

    Bytes response_wire = encodeNegTokenRespWire(NegState::AcceptIncomplete, KRB5_OID,
                                                textBytes("response-token"),
                                                textBytes("response-mic"));
    ParseResult response_parsed = tryParseSpnegoToken(response_wire);
    CHECK(response_parsed.ok);
    CHECK(response_parsed.token.kind == ParsedToken::Kind::Response);
    const NegTokenResp& response = response_parsed.token.response;
    CHECK(response.neg_state.has_value());
    CHECK(*response.neg_state == NegState::AcceptIncomplete);
    CHECK(response.supported_mech.has_value());
    CHECK(*response.supported_mech == KRB5_OID);
    CHECK(response.response_token.has_value());
    CHECK(*response.response_token == textBytes("response-token"));
    CHECK(response.mech_list_mic.has_value());
    CHECK(*response.mech_list_mic == textBytes("response-mic"));
    CHECK(response_wire[0] == kDerContext1);
}

void testNormalMultiRoundNegotiation() {
    Rig rig(defaultPolicy(), dualMechanismConfig());
    DriveResult drive = driveFullExchange(rig);
    CHECK(drive.ok);
    if (!drive.ok) {
        std::cerr << "normal drive failed at " << drive.stage << " code "
                  << static_cast<int>(drive.error_code) << '\n';
    }
    CHECK(rig.initiator.completed());
    CHECK(rig.acceptor.completed());
    CHECK(rig.acceptor.diagnostics().mic_required);
    CHECK(rig.acceptor.diagnostics().mic_verified);
    CHECK(rig.clientKrb5.get_mic_calls == 1);
    CHECK(rig.serverKrb5.verify_mic_calls == 1);
    CHECK(rig.clientKrb5.last_mic_message == rig.originalListDer);
    CHECK(rig.serverKrb5.last_verify_message == rig.originalListDer);
}

void testPreferredFallbackAndRenegotiation() {
    Rig rig(ntlmPreferredPolicy(), dualMechanismConfig());

    SpnegoResult start = rig.initiator.start();
    CHECK(start.status == SpnegoStatus::NeedMore);
    SpnegoResult first_reply = rig.acceptor.process(start.token);
    CHECK(first_reply.status == SpnegoStatus::NeedMore);
    CHECK(rig.acceptor.diagnostics().optimistic_token_ignored);
    CHECK(rig.serverKrb5.received_tokens.empty());

    ParseResult reply_parsed = tryParseSpnegoToken(first_reply.token);
    CHECK(reply_parsed.ok);
    CHECK(reply_parsed.token.response.supported_mech.has_value());
    CHECK(*reply_parsed.token.response.supported_mech == NTLM_OID);
    CHECK(!reply_parsed.token.response.response_token.has_value());

    Rig full_rig(ntlmPreferredPolicy(), dualMechanismConfig());
    DriveResult drive = driveFullExchange(full_rig);
    CHECK(drive.ok);
    if (!drive.ok) {
        std::cerr << "fallback drive failed at " << drive.stage << " code "
                  << static_cast<int>(drive.error_code) << '\n';
    }
    CHECK(full_rig.acceptor.completed());
    CHECK(full_rig.initiator.completed());
    CHECK(full_rig.acceptor.selectedMechanism().has_value());
    CHECK(*full_rig.acceptor.selectedMechanism() == NTLM_OID);
    CHECK(full_rig.serverKrb5.received_tokens.empty());
    CHECK(full_rig.serverNtlm.verify_mic_calls == 1);
    CHECK(full_rig.clientNtlm.get_mic_calls == 1);
    CHECK(full_rig.clientNtlm.last_mic_message == full_rig.originalListDer);
    CHECK(full_rig.serverNtlm.last_verify_message == full_rig.originalListDer);
}

void testMitmDeletesStrongMechanismAndMicFails() {
    Rig rig(ntlmPreferredPolicy(), dualMechanismConfig());

    SpnegoResult start = rig.initiator.start();
    CHECK(start.status == SpnegoStatus::NeedMore);

    Bytes downgraded_init = encodeNegTokenInitWire({NTLM_OID});
    SpnegoResult acceptor_first = rig.acceptor.process(downgraded_init);
    CHECK(acceptor_first.status == SpnegoStatus::NeedMore);

    SpnegoResult initiator_first = rig.initiator.process(acceptor_first.token);
    CHECK(initiator_first.status == SpnegoStatus::NeedMore);

    SpnegoResult acceptor_challenge = rig.acceptor.process(initiator_first.token);
    CHECK(acceptor_challenge.status == SpnegoStatus::NeedMore);

    SpnegoResult initiator_final = rig.initiator.process(acceptor_challenge.token);
    CHECK(initiator_final.status == SpnegoStatus::NeedMore);
    CHECK(initiator_final.diagnostics.mic_generated);

    SpnegoResult acceptor_final = rig.acceptor.process(initiator_final.token);
    CHECK(acceptor_final.status == SpnegoStatus::DowngradeOrMicFailure);
    CHECK(acceptor_final.diagnostics.error.code ==
          SpnegoErrorCode::MicVerificationFailed);
    CHECK(rig.acceptor.failed());

    Bytes downgraded_list_der = encodeMechTypeListTlv({NTLM_OID});
    CHECK(rig.serverNtlm.last_verify_message == downgraded_list_der);
    CHECK(rig.clientNtlm.last_mic_message == rig.originalListDer);
    CHECK(!rig.serverNtlm.last_verify_ok);
}

void testStrippedMecheListMicFailsAtGate() {
    Rig rig(ntlmPreferredPolicy(), dualMechanismConfig());

    SpnegoResult start = rig.initiator.start();
    CHECK(start.status == SpnegoStatus::NeedMore);

    SpnegoResult first_reply = rig.acceptor.process(start.token);
    CHECK(first_reply.status == SpnegoStatus::NeedMore);
    SpnegoResult client_ntlm_init = rig.initiator.process(first_reply.token);
    CHECK(client_ntlm_init.status == SpnegoStatus::NeedMore);

    SpnegoResult server_challenge = rig.acceptor.process(client_ntlm_init.token);
    CHECK(server_challenge.status == SpnegoStatus::NeedMore);
    SpnegoResult client_final = rig.initiator.process(server_challenge.token);
    CHECK(client_final.status == SpnegoStatus::NeedMore);

    ParseResult final_parsed = tryParseSpnegoToken(client_final.token);
    CHECK(final_parsed.ok);
    CHECK(final_parsed.token.response.mech_list_mic.has_value());

    Bytes stripped = stripMecheListMic(client_final.token);
    SpnegoResult stripped_result = rig.acceptor.process(stripped);
    CHECK(stripped_result.status == SpnegoStatus::DowngradeOrMicFailure);
    CHECK(stripped_result.diagnostics.error.code ==
          SpnegoErrorCode::MissingMechListMic);
    CHECK(rig.acceptor.failed());
}

void testContradictorySupportedMechOnInitiatorAndAcceptor() {
    Rig initiator_rig(defaultPolicy(), dualMechanismConfig());
    SpnegoResult start = initiator_rig.initiator.start();
    CHECK(start.status == SpnegoStatus::NeedMore);

    Bytes first_server = encodeNegTokenRespWire(
        NegState::AcceptIncomplete, KRB5_OID, textBytes("SERVER-KRB5-CHALLENGE"),
        std::nullopt);
    SpnegoResult first_client_reply = initiator_rig.initiator.process(first_server);
    CHECK(first_client_reply.status == SpnegoStatus::NeedMore);
    CHECK(first_client_reply.diagnostics.mic_generated);

    Bytes contradictory_completion = encodeNegTokenRespWire(
        NegState::AcceptCompleted, NTLM_OID, std::nullopt, std::nullopt);
    SpnegoResult contradiction = initiator_rig.initiator.process(contradictory_completion);
    CHECK(contradiction.status == SpnegoStatus::DowngradeOrMicFailure);
    CHECK(contradiction.diagnostics.error.code ==
          SpnegoErrorCode::ContradictorySupportedMech);
    CHECK(initiator_rig.initiator.failed());

    Rig acceptor_rig(defaultPolicy(), dualMechanismConfig());
    SpnegoResult acceptor_start = acceptor_rig.initiator.start();
    SpnegoResult server_reply = acceptor_rig.acceptor.process(acceptor_start.token);
    CHECK(server_reply.status == SpnegoStatus::NeedMore);

    Bytes contradictory_client = encodeNegTokenRespWire(
        std::nullopt, NTLM_OID, textBytes("CLIENT-KRB5-FINAL"), std::nullopt);
    SpnegoResult acceptor_contradiction =
        acceptor_rig.acceptor.process(contradictory_client);
    CHECK(acceptor_contradiction.status == SpnegoStatus::DowngradeOrMicFailure);
    CHECK(acceptor_contradiction.diagnostics.error.code ==
          SpnegoErrorCode::ContradictorySupportedMech);
    CHECK(acceptor_rig.acceptor.failed());
}

void testSingleMechanismOneRoundMayOmitMic() {
    MechanismRegistry client_registry;
    MechanismRegistry server_registry;
    bool client_process_called = false;
    bool server_process_called = false;
    bool get_mic_called = false;
    bool verify_mic_called = false;

    MechanismBinding binding;
    binding.oid = ONE_SHOT_OID;
    binding.display_name = "one-shot";
    binding.handlers.supports_mic = true;
    binding.handlers.process_token = [&](const Bytes& token) -> MechanismTokenResult {
        if (token.empty()) {
            client_process_called = true;
            return MechanismTokenResult{MechanismStep::Complete, textBytes("ONE-SHOT-CLIENT"), ""};
        }
        server_process_called = true;
        return MechanismTokenResult{MechanismStep::Complete, Bytes{}, ""};
    };
    binding.handlers.get_mic = [&](const Bytes&) -> MechanismMicResult {
        get_mic_called = true;
        return MechanismMicResult{true, Bytes{0x01, 0x02}, ""};
    };
    binding.handlers.verify_mic = [&](const Bytes&, const Bytes&) -> MechanismVerifyResult {
        verify_mic_called = true;
        return MechanismVerifyResult{true, ""};
    };
    client_registry.registerMechanism(binding);
    server_registry.registerMechanism(binding);

    InitiatorConfig config;
    config.offered_mechanisms = {ONE_SHOT_OID};
    NegotiationPolicy policy;

    SpnegoInitiator initiator(config, client_registry);
    SpnegoAcceptor acceptor(policy, server_registry);

    SpnegoResult start = initiator.start();
    CHECK(start.status == SpnegoStatus::NeedMore);
    CHECK(client_process_called);

    SpnegoResult accepted = acceptor.process(start.token);
    CHECK(accepted.status == SpnegoStatus::Completed);
    CHECK(acceptor.completed());
    CHECK(!acceptor.diagnostics().mic_required);
    CHECK(!acceptor.diagnostics().mic_verified);
    CHECK(server_process_called);
    CHECK(!get_mic_called);
    CHECK(!verify_mic_called);

    SpnegoResult initiator_done = initiator.process(accepted.token);
    CHECK(initiator_done.status == SpnegoStatus::Completed);
    CHECK(initiator.completed());
}

void testStrictDerRejectsMalformedAndInjection() {
    const Bytes valid_wire = encodeNegTokenInitWire({KRB5_OID, NTLM_OID});

    ParseResult trailing = tryParseSpnegoToken([&] {
        Bytes mutated = valid_wire;
        mutated.push_back(0x00);
        return mutated;
    }());
    CHECK(!trailing.ok);
    CHECK(trailing.diagnostic.code == SpnegoErrorCode::TrailingBytes);

    Bytes truncated = valid_wire;
    truncated.resize(std::max<std::size_t>(1, truncated.size() / 2));
    ParseResult truncated_result = tryParseSpnegoToken(truncated);
    CHECK(!truncated_result.ok);
    CHECK(truncated_result.diagnostic.code == SpnegoErrorCode::TruncatedTlv);

    ParseResult indefinite = tryParseSpnegoToken(Bytes{0x30, 0x80, 0x00});
    CHECK(!indefinite.ok);
    CHECK(indefinite.diagnostic.code == SpnegoErrorCode::IndefiniteLengthEncoding);

    ParseResult non_minimal = tryParseSpnegoToken(Bytes{0x60, 0x81, 0x01, 0x00});
    CHECK(!non_minimal.ok);
    CHECK(non_minimal.diagnostic.code == SpnegoErrorCode::NonMinimalLength);

    const Bytes bad_oid_tlv = Bytes{0x06, 0x03, 0x2B, 0x80, 0x01};
    const Bytes bad_oid_list = encodeDerTlv(kDerTagSequence, bad_oid_tlv);
    ParseResult bad_oid = tryParseSpnegoToken(wrapInitWithListTlv(bad_oid_list));
    CHECK(!bad_oid.ok);
    CHECK(bad_oid.diagnostic.code == SpnegoErrorCode::InvalidOidEncoding);

    const Bytes valid_list = encodeMechTypeListTlv({KRB5_OID});
    const Bytes duplicate_fields =
        concatBytes(encodeDerTlv(kDerContext0, valid_list),
                    encodeDerTlv(kDerContext0, valid_list));
    const Bytes duplicate_field_sequence = encodeDerTlv(kDerTagSequence, duplicate_fields);
    ParseResult duplicate_tags =
        tryParseSpnegoToken(wrapInitSequence(duplicate_field_sequence));
    CHECK(!duplicate_tags.ok);
    CHECK(duplicate_tags.diagnostic.code == SpnegoErrorCode::DuplicateContextTag);

    const Bytes token_field =
        encodeDerTlv(kDerContext2, encodeDerTlv(kDerTagOctetString, textBytes("x")));
    const Bytes type_field = encodeDerTlv(kDerContext0, valid_list);
    const Bytes out_of_order_sequence = encodeDerTlv(
        kDerTagSequence, concatBytes(token_field, type_field));
    ParseResult out_of_order =
        tryParseSpnegoToken(wrapInitSequence(out_of_order_sequence));
    CHECK(!out_of_order.ok);
    CHECK(out_of_order.diagnostic.code == SpnegoErrorCode::ContextTagOrder);

    const Bytes duplicate_oid_content =
        concatBytes(encodeOidTlv(KRB5_OID), encodeOidTlv(KRB5_OID));
    const Bytes duplicate_oid_list = encodeDerTlv(kDerTagSequence, duplicate_oid_content);
    ParseResult duplicate_oids =
        tryParseSpnegoToken(wrapInitWithListTlv(duplicate_oid_list));
    CHECK(!duplicate_oids.ok);
    CHECK(duplicate_oids.diagnostic.code == SpnegoErrorCode::DuplicateOid);

    bool encoder_rejected_duplicate = false;
    try {
        (void)encodeNegTokenInitWire({KRB5_OID, KRB5_OID});
    } catch (const SpnegoParseError& error) {
        encoder_rejected_duplicate = error.code == SpnegoErrorCode::DuplicateOid;
    }
    CHECK(encoder_rejected_duplicate);

    ParseResult wrong_top = tryParseSpnegoToken(encodeDerTlv(kDerTagSequence, valid_list));
    CHECK(!wrong_top.ok);
    CHECK(wrong_top.diagnostic.code == SpnegoErrorCode::InvalidTopLevelTag);
}

void testUnknownMechanismAndRejectPaths() {
    MechanismRegistry empty_registry;
    SpnegoAcceptor acceptor(NegotiationPolicy{}, empty_registry);
    Bytes init = encodeNegTokenInitWire({CUSTOM_FALLBACK_OID});
    SpnegoResult result = acceptor.process(init);
    CHECK(result.status == SpnegoStatus::ProtocolError);
    CHECK(result.diagnostics.error.code == SpnegoErrorCode::PolicySelectionFailed);
    CHECK(acceptor.failed());

    SpnegoInitiator initiator(InitiatorConfig{std::vector<Oid>{CUSTOM_FALLBACK_OID}, true,
                                                true, true, 16U * 1024U * 1024U},
                               empty_registry);
    SpnegoResult start = initiator.start();
    CHECK(start.status == SpnegoStatus::CallbackError);
    CHECK(start.diagnostics.error.code == SpnegoErrorCode::UnknownMechanism);
}

} // namespace

int main() {
    testDerCodecRoundTrip();
    testNormalMultiRoundNegotiation();
    testPreferredFallbackAndRenegotiation();
    testMitmDeletesStrongMechanismAndMicFails();
    testStrippedMecheListMicFailsAtGate();
    testContradictorySupportedMechOnInitiatorAndAcceptor();
    testSingleMechanismOneRoundMayOmitMic();
    testStrictDerRejectsMalformedAndInjection();
    testUnknownMechanismAndRejectPaths();

    std::cout << "SPNEGO tests: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
