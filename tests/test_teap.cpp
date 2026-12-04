#include "teap/teap.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace teap;

namespace {

int g_checks = 0;
int g_failures = 0;

Bytes& operator+=(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
    return destination;
}

void report_check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK failed: " << expression << " at " << file << ':' << line << '\n';
    }
}

void report_status(const Status& status, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!status.ok()) {
        ++g_failures;
        std::cerr << "CHECK_OK failed: " << expression << " -> "
                  << error_code_name(status.code) << ": " << status.message
                  << " at " << file << ':' << line << '\n';
    }
}

void report_error(ErrorCode expected, const Status& status, const char* expression,
                  const char* file, int line) {
    ++g_checks;
    if (status.ok() || status.code != expected) {
        ++g_failures;
        std::cerr << "CHECK_ERROR failed: " << expression << " expected "
                  << error_code_name(expected) << " got " << error_code_name(status.code)
                  << ": " << status.message << " at " << file << ':' << line << '\n';
    }
}

#define CHECK(condition) report_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_OK(expression) report_status((expression), #expression, __FILE__, __LINE__)
#define CHECK_ERROR(code, expression) \
    report_error(ErrorCode::code, (expression), #expression, __FILE__, __LINE__)

Bytes pattern_bytes(std::uint8_t seed, std::size_t length) {
    Bytes result(length);
    for (std::size_t i = 0; i < length; ++i) {
        result[i] = static_cast<Byte>(seed + static_cast<std::uint8_t>(i * 7U));
    }
    return result;
}

std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> nonce_bytes(std::uint8_t seed) {
    std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH> nonce{};
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<Byte>(seed + static_cast<std::uint8_t>(i));
    }
    return nonce;
}

RoundKeyMaterial round_keys(std::uint32_t round) {
    RoundKeyMaterial keys;
    keys.msk = pattern_bytes(static_cast<std::uint8_t>(0x10 + round * 4), 64);
    keys.emsk = pattern_bytes(static_cast<std::uint8_t>(0x50 + round * 4), 64);
    return keys;
}

SessionOuterContext make_outer_context(std::uint8_t marker) {
    SessionOuterContext context;
    context.seed_s_imck0 = pattern_bytes(marker, 40);
    context.server_outer_tlvs =
        encode_tlv(static_cast<std::uint16_t>(TlvType::AuthorityId),
                   ByteView(std::string("teap-server-outer")), false);
    context.peer_outer_tlvs =
        encode_tlv(static_cast<std::uint16_t>(TlvType::IdentityType),
                   encode_identity_type(IdentityTypeValue::User), false);
    context.negotiated_version = TEAP_VERSION_1;
    context.first_eap_type = EAP_TYPE_TEAP;
    return context;
}

BindingBufferContext make_buffer_context(const SessionOuterContext& outer) {
    BindingBufferContext context;
    context.eap_type = outer.first_eap_type;
    context.include_eap_type = true;
    context.server_outer_tlvs = ByteView(outer.server_outer_tlvs);
    context.peer_outer_tlvs = ByteView(outer.peer_outer_tlvs);
    return context;
}

Bytes build_binding_tlv(const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>& nonce,
                       const CompoundKeys& keys, const SessionOuterContext& outer,
                       BindingLevel level = BindingLevel::EmskAndMsk,
                       std::uint8_t received_version = TEAP_VERSION_1,
                       BindingSubType subtype = BindingSubType::Response) {
    CryptoBindingBuildParams params;
    params.version = TEAP_VERSION_1;
    params.received_version = received_version;
    params.subtype = subtype;
    params.level = level;
    params.nonce = nonce;
    params.keys = &keys;
    params.context = make_buffer_context(outer);
    params.hmac = outer.hmac;

    TlvRecord binding;
    Status status = build_crypto_binding_tlv(params, binding);
    CHECK(status.ok());
    return binding.raw;
}

Bytes peer_success_stream(const RoundChallenge& challenge,
                          const SessionOuterContext& outer,
                          bool include_result = false,
                          BindingLevel level = BindingLevel::EmskAndMsk,
                          std::uint8_t received_version = TEAP_VERSION_1,
                          const std::array<Byte, CRYPTO_BINDING_NONCE_LENGTH>* nonce = nullptr,
                          const CompoundKeys* key_override = nullptr,
                          const SessionOuterContext* outer_override = nullptr) {
    const SessionOuterContext& effective_outer =
        outer_override != nullptr ? *outer_override : outer;
    const CompoundKeys& effective_keys =
        key_override != nullptr ? *key_override : challenge.keys;
    const auto& effective_nonce = nonce != nullptr ? *nonce : challenge.nonce;

    Bytes stream = encode_tlv(static_cast<std::uint16_t>(TlvType::IntermediateResult),
                               encode_result_status(ResultStatus::Success), true);
    stream += build_binding_tlv(effective_nonce, effective_keys, effective_outer, level,
                                received_version, BindingSubType::Response);
    if (include_result) {
        stream += encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                             encode_result_status(ResultStatus::Success), true);
    }
    return stream;
}

ArbiterConfig dual_binding_config() {
    ArbiterConfig config;
    config.binding.requirement = BindingRequirement::EmskAndMsk;
    config.binding.expected_subtype = BindingSubType::Response;
    config.require_intermediate_result_success = true;
    return config;
}

void test_sha256_and_hmac_vectors() {
    const auto sha_abc = Sha256::hash(ByteView(std::string("abc")));
    CHECK(to_hex(ByteView(sha_abc)) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    Bytes key(20, 0x0b);
    const auto mac = hmac_sha256(ByteView(key), ByteView(std::string("Hi There")));
    CHECK(to_hex(ByteView(mac)) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    CHECK(constant_time_equal(ByteView(mac), ByteView(mac)));
    std::array<Byte, 32> changed = mac;
    changed[0] ^= 0x01;
    CHECK(!constant_time_equal(ByteView(mac), ByteView(changed)));
}

void test_tlv_codec_and_strict_parser() {
    Bytes stream;
    stream += encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                         encode_result_status(ResultStatus::Success), true);
    stream += encode_tlv(static_cast<std::uint16_t>(TlvType::IdentityType),
                         encode_identity_type(IdentityTypeValue::Machine), true);
    stream += encode_eap_payload(ByteView(pattern_bytes(0x77, 12)));

    TlvMessage message;
    CHECK_OK(parse_tlv_stream(stream, message));
    CHECK(message.tlvs.size() == 3);

    ResultStatus result{};
    CHECK_OK(decode_result_status(*message.find(TlvType::Result), result));
    CHECK(result == ResultStatus::Success);

    IdentityTypeValue identity{};
    CHECK_OK(decode_identity_type(*message.find(TlvType::IdentityType), identity));
    CHECK(identity == IdentityTypeValue::Machine);
    CHECK(message.find(TlvType::EapPayload)->value.size() == 12);

    const Bytes nak = encode_nak_tlv(ByteView(pattern_bytes(0x04, 4)));
    TlvMessage nak_message;
    CHECK_OK(parse_tlv_stream(nak, nak_message));
    CHECK(nak_message.find(TlvType::Nak)->value.size() == 4);

    const Bytes error_tlv = encode_error_code(1001);
    TlvMessage error_message;
    CHECK_OK(parse_tlv_stream(error_tlv, error_message));
    std::uint16_t error_code = 0;
    CHECK_OK(decode_error_code(*error_message.find(TlvType::Error), error_code));
    CHECK(error_code == 1001);

    const Bytes truncated = {0x80, 0x03, 0x00, 0x02, 0x01};
    TlvMessage ignored;
    CHECK_ERROR(TlvTruncated, parse_tlv_stream(truncated, ignored));

    Bytes trailing =
        encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                   encode_result_status(ResultStatus::Success), true);
    trailing.push_back(0x00);
    CHECK_ERROR(TlvTruncated, parse_tlv_stream(trailing, ignored));

    const Bytes unknown_mandatory = {0xA7, 0x0F, 0x00, 0x00};
    CHECK_ERROR(UnknownMandatoryTlv, parse_tlv_stream(unknown_mandatory, ignored));

    const Bytes unknown_optional = {0x27, 0x0F, 0x00, 0x00};
    CHECK_OK(parse_tlv_stream(unknown_optional, ignored));
    CHECK(ignored.tlvs.size() == 1);
    CHECK(!ignored.tlvs.front().mandatory);
    CHECK(ignored.tlvs.front().type == 9999);

    const Bytes reserved_bit = {0xC7, 0x0F, 0x00, 0x00};
    CHECK_ERROR(ReservedTlvBit, parse_tlv_stream(reserved_bit, ignored));

    const Bytes bad_result = encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                                        Bytes{0x00, 0x03}, true);
    CHECK_OK(parse_tlv_stream(bad_result, ignored));
    ResultStatus bad_status{};
    CHECK_ERROR(InvalidResultValue,
                decode_result_status(*ignored.find(TlvType::Result), bad_status));
}

void test_basic_password_tlv() {
    const std::string username_text = "alice@example";
    const std::string password_text = "secret-pw";
    const Bytes username(username_text.begin(), username_text.end());
    const Bytes password(password_text.begin(), password_text.end());
    const Bytes tlv = encode_basic_password_auth_response(username, password);

    TlvMessage message;
    CHECK_OK(parse_tlv_stream(tlv, message));
    bool has_username = false;
    Bytes decoded_username;
    Bytes decoded_password;
    CHECK_OK(decode_basic_password_auth_response(
        *message.find(TlvType::BasicPasswordAuthResponse), has_username,
        decoded_username, decoded_password));
    CHECK(has_username);
    CHECK(decoded_username == username);
    CHECK(decoded_password == password);
}

void test_packet_header_validation() {
    const Bytes payload = encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                                     encode_result_status(ResultStatus::Success), true);
    const Bytes packet = build_teap_packet(EAP_CODE_RESPONSE, 17, payload);

    TeapPacket parsed;
    CHECK_OK(parse_teap_packet(packet, parsed));
    CHECK(parsed.eap.code == EAP_CODE_RESPONSE);
    CHECK(parsed.eap.identifier == 17);
    CHECK(parsed.eap.length == packet.size());
    CHECK(parsed.teap.version == TEAP_VERSION_1);
    CHECK(parsed.payload.equals(ByteView(payload)));

    const Bytes bad_version =
        build_teap_packet(EAP_CODE_REQUEST, 1, payload, 0, 0, 2);
    TeapPacket ignored_packet;
    CHECK_ERROR(InvalidTeapVersion, parse_teap_packet(bad_version, ignored_packet));

    Bytes wrong_type = packet;
    wrong_type[4] = 54;
    CHECK_ERROR(UnsupportedEapType, parse_teap_packet(wrong_type, ignored_packet));

    Bytes truncated = packet;
    truncated.pop_back();
    CHECK_ERROR(Truncated, parse_teap_packet(truncated, ignored_packet));

    Bytes trailing = packet;
    trailing.push_back(0x00);
    CHECK_ERROR(TrailingBytes, parse_teap_packet(trailing, ignored_packet));

    const Bytes illegal_l =
        build_teap_packet(EAP_CODE_REQUEST, 2, payload,
                           TEAP_FLAG_LENGTH_INCLUDED, static_cast<std::uint32_t>(payload.size()));
    CHECK_ERROR(UnexpectedLengthBit, parse_teap_packet(illegal_l, ignored_packet));

    const Bytes bad_code = build_teap_packet(EAP_CODE_SUCCESS, 3, payload);
    CHECK_ERROR(InvalidEapHeader, parse_teap_packet(bad_code, ignored_packet));

    const Bytes start_packet =
        build_teap_packet(EAP_CODE_REQUEST, 0, ByteView{}, TEAP_FLAG_START);
    TeapPacket start_parsed;
    CHECK_OK(parse_teap_packet(start_packet, start_parsed));
    CHECK(start_parsed.teap.start);
    CHECK((start_parsed.teap.flags & TEAP_FLAG_START) != 0);
}

void test_fragment_reassembly() {
    const Bytes message = pattern_bytes(0x31, 123);
    const std::vector<Bytes> fragments = fragment_teap_message(message, 37, 9,
                                                               EAP_CODE_REQUEST);
    CHECK(fragments.size() == 4);
    CHECK((fragments[0][5] & TEAP_FLAG_LENGTH_INCLUDED) != 0);
    CHECK((fragments[0][5] & TEAP_FLAG_MORE_FRAGMENTS) != 0);
    CHECK(load_be32(fragments[0].data() + 8) == message.size());
    CHECK((fragments[1][5] & TEAP_FLAG_LENGTH_INCLUDED) == 0);
    CHECK((fragments[1][5] & TEAP_FLAG_MORE_FRAGMENTS) != 0);
    CHECK((fragments.back()[5] & TEAP_FLAG_MORE_FRAGMENTS) == 0);

    Bytes reassembled;
    ReassemblyConfig config;
    CHECK_OK(reassemble_packets(fragments, reassembled, config));
    CHECK(reassembled == message);

    FragmentAssembler assembler(config);
    Bytes complete;
    TeapPacket first_packet;
    CHECK_OK(assembler.feed_wire(fragments[0], complete, &first_packet));
    CHECK(assembler.is_assembling());
    CHECK(first_packet.teap.message_length == message.size());

    const Bytes continuation =
        build_teap_packet(EAP_CODE_REQUEST, 9, ByteView(std::string("abc")),
                          TEAP_FLAG_MORE_FRAGMENTS);
    FragmentAssembler orphan_assembler(config);
    CHECK_ERROR(FragmentOrder, orphan_assembler.feed_wire(continuation, complete));

    CHECK_OK(assembler.feed_wire(fragments[1], complete));
    const Bytes length_in_middle =
        build_teap_packet(EAP_CODE_REQUEST, 9, ByteView(std::string("x")),
                          TEAP_FLAG_LENGTH_INCLUDED | TEAP_FLAG_MORE_FRAGMENTS, 123);
    CHECK_ERROR(FragmentOrder, assembler.feed_wire(length_in_middle, complete));

    ReassemblyConfig small_config;
    small_config.max_message_bytes = 128;
    FragmentAssembler overflow_assembler(small_config);
    const Bytes oversized_first =
        build_teap_packet(EAP_CODE_REQUEST, 1, ByteView(std::string("abcd")),
                          TEAP_FLAG_LENGTH_INCLUDED | TEAP_FLAG_MORE_FRAGMENTS, 1000);
    CHECK_ERROR(LengthOverflow, overflow_assembler.feed_wire(oversized_first, complete));

    FragmentAssembler mismatch_assembler(config);
    const Bytes first =
        build_teap_packet(EAP_CODE_REQUEST, 1, ByteView(std::string("abcd")),
                          TEAP_FLAG_LENGTH_INCLUDED | TEAP_FLAG_MORE_FRAGMENTS, 10);
    const Bytes middle =
        build_teap_packet(EAP_CODE_REQUEST, 1, ByteView(std::string("efg")),
                          TEAP_FLAG_MORE_FRAGMENTS);
    const Bytes last =
        build_teap_packet(EAP_CODE_REQUEST, 1, ByteView(std::string("hi")), 0);
    CHECK_OK(mismatch_assembler.feed_wire(first, complete));
    CHECK_OK(mismatch_assembler.feed_wire(middle, complete));
    CHECK_ERROR(LengthMismatch, mismatch_assembler.feed_wire(last, complete));
}

void test_multi_round_dual_binding_passes() {
    SessionOuterContext outer = make_outer_context(0x11);
    TeapArbiter arbiter(outer, dual_binding_config());

    for (std::uint32_t round = 0; round < 2; ++round) {
        RoundChallenge challenge;
        const auto nonce = nonce_bytes(static_cast<std::uint8_t>(0x20 + round * 8));
        CHECK_OK(arbiter.begin_round(round_keys(round), ByteView(nonce), challenge));
        CHECK(challenge.round_index == round);
        CHECK(challenge.server_tlv_stream.size() > 4 + CRYPTO_BINDING_VALUE_LENGTH);

        const Bytes peer_stream =
            peer_success_stream(challenge, outer, round == 1);
        PeerArbitrationDecision decision;
        CHECK_OK(arbiter.process_peer_tlv_stream(peer_stream, decision));
        CHECK(decision.round_completed);
        CHECK(decision.completed_rounds == round + 1);
        CHECK(decision.binding.emsk_verified);
        CHECK(decision.binding.msk_verified);

        if (round == 0) {
            CHECK(!decision.terminal_success);
            CHECK(!arbiter.session_complete());
        } else {
            CHECK(decision.terminal_success);
            CHECK(arbiter.session_complete());
        }
    }
    CHECK(arbiter.completed_rounds() == 2);
}

void test_mitm_spliced_binding_mac_mismatch() {
    SessionOuterContext legitimate_outer = make_outer_context(0x31);
    TeapArbiter server(legitimate_outer, dual_binding_config());

    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0x40);
    CHECK_OK(server.begin_round(round_keys(0), ByteView(nonce), challenge));

    SessionOuterContext attacker_outer = make_outer_context(0x99);
    CompoundKeyDeriver attacker_deriver(attacker_outer.seed_s_imck0, attacker_outer.hmac);
    CompoundKeys attacker_keys;
    CHECK_OK(attacker_deriver.advance(round_keys(0), attacker_keys));

    const Bytes spliced_stream =
        peer_success_stream(challenge, legitimate_outer, false,
                            BindingLevel::EmskAndMsk, TEAP_VERSION_1,
                            &challenge.nonce, &attacker_keys, &attacker_outer);

    PeerArbitrationDecision decision;
    CHECK_ERROR(MacMismatch, server.process_peer_tlv_stream(spliced_stream, decision));
    CHECK(server.failed());
}

void test_compound_mac_binds_outer_context_and_key() {
    SessionOuterContext outer = make_outer_context(0x55);
    CompoundKeyDeriver deriver(outer.seed_s_imck0, outer.hmac);
    CompoundKeys keys;
    CHECK_OK(deriver.advance(round_keys(2), keys));

    const auto nonce = nonce_bytes(0x60);
    const Bytes raw_binding = build_binding_tlv(nonce, keys, outer);

    TlvMessage message;
    CHECK_OK(parse_tlv_stream(raw_binding, message));
    CryptoBinding binding;
    CHECK_OK(parse_crypto_binding(*message.find(TlvType::CryptoBinding), binding));

    BindingPolicy policy;
    policy.expected_subtype = BindingSubType::Response;
    policy.requirement = BindingRequirement::EmskAndMsk;
    BindingVerificationResult result;
    CHECK_OK(verify_crypto_binding(binding, ByteView(nonce), keys,
                                   make_buffer_context(outer), policy, outer.hmac, result));
    CHECK(result.emsk_verified && result.msk_verified);

    Bytes tampered_server_outer = outer.server_outer_tlvs;
    tampered_server_outer[tampered_server_outer.size() - 1] ^= 0x01;
    SessionOuterContext tampered_outer = outer;
    tampered_outer.server_outer_tlvs = tampered_server_outer;
    CHECK_ERROR(MacMismatch,
                verify_crypto_binding(binding, ByteView(nonce), keys,
                                      make_buffer_context(tampered_outer), policy,
                                      tampered_outer.hmac, result));

    CryptoBinding tampered_mac = binding;
    tampered_mac.msk_mac[0] ^= 0x01;
    CHECK_ERROR(MacMismatch,
                verify_crypto_binding(tampered_mac, ByteView(nonce), keys,
                                      make_buffer_context(outer), policy, outer.hmac, result));

    CompoundKeys other_keys = keys;
    other_keys.msk_cmk[0] ^= 0x01;
    other_keys.emsk_cmk[0] ^= 0x01;
    CHECK_ERROR(MacMismatch,
                verify_crypto_binding(binding, ByteView(nonce), other_keys,
                                      make_buffer_context(outer), policy, outer.hmac, result));
}

void test_missing_binding_with_forged_result_rejected() {
    SessionOuterContext outer = make_outer_context(0x71);
    TeapArbiter arbiter(outer, dual_binding_config());

    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0x80);
    CHECK_OK(arbiter.begin_round(round_keys(0), ByteView(nonce), challenge));

    Bytes forged_stream = encode_tlv(
        static_cast<std::uint16_t>(TlvType::IntermediateResult),
        encode_result_status(ResultStatus::Success), true);
    forged_stream += encode_tlv(static_cast<std::uint16_t>(TlvType::Result),
                               encode_result_status(ResultStatus::Success), true);

    PeerArbitrationDecision decision;
    CHECK_ERROR(MissingCryptoBinding, arbiter.process_peer_tlv_stream(forged_stream, decision));
    CHECK(arbiter.failed());
}

void test_peer_intermediate_failure_rejected() {
    SessionOuterContext outer = make_outer_context(0x7A);
    TeapArbiter arbiter(outer, dual_binding_config());

    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0x7B);
    CHECK_OK(arbiter.begin_round(round_keys(0), ByteView(nonce), challenge));

    Bytes stream = encode_tlv(
        static_cast<std::uint16_t>(TlvType::IntermediateResult),
        encode_result_status(ResultStatus::Failure), true);
    stream += build_binding_tlv(nonce, challenge.keys, outer);

    PeerArbitrationDecision decision;
    CHECK_ERROR(IntermediateResultFailed, arbiter.process_peer_tlv_stream(stream, decision));
    CHECK(arbiter.failed());
}

void test_dual_binding_policy_rejects_msk_only_downgrade() {
    SessionOuterContext outer = make_outer_context(0x81);
    TeapArbiter arbiter(outer, dual_binding_config());

    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0x90);
    CHECK_OK(arbiter.begin_round(round_keys(1), ByteView(nonce), challenge));

    const Bytes downgraded_stream = peer_success_stream(
        challenge, outer, false, BindingLevel::Msk);
    PeerArbitrationDecision decision;
    CHECK_ERROR(CryptoBindingPolicy,
                arbiter.process_peer_tlv_stream(downgraded_stream, decision));
    CHECK(arbiter.failed());
}

void test_received_version_downgrade_rejected() {
    SessionOuterContext outer = make_outer_context(0x91);
    TeapArbiter arbiter(outer, dual_binding_config());

    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0xA0);
    CHECK_OK(arbiter.begin_round(round_keys(0), ByteView(nonce), challenge));

    Bytes stream = encode_tlv(
        static_cast<std::uint16_t>(TlvType::IntermediateResult),
        encode_result_status(ResultStatus::Success), true);
    Bytes binding = build_binding_tlv(nonce, challenge.keys, outer,
                                      BindingLevel::EmskAndMsk, TEAP_VERSION_1);
    binding[4 + CB_RECEIVED_VERSION_OFFSET] = 0;
    stream += binding;

    PeerArbitrationDecision decision;
    CHECK_ERROR(CryptoBindingVersionMismatch,
                arbiter.process_peer_tlv_stream(stream, decision));
}

void test_nonce_replay_and_mismatch_rejected() {
    SessionOuterContext outer = make_outer_context(0xA1);
    TeapArbiter arbiter(outer, dual_binding_config());

    RoundChallenge first;
    const auto first_nonce = nonce_bytes(0xB0);
    CHECK_OK(arbiter.begin_round(round_keys(0), ByteView(first_nonce), first));
    const Bytes first_stream = peer_success_stream(first, outer);
    PeerArbitrationDecision decision;
    CHECK_OK(arbiter.process_peer_tlv_stream(first_stream, decision));
    CHECK(decision.round_completed);

    CHECK_ERROR(NonceReplay, arbiter.process_peer_tlv_stream(first_stream, decision));

    TeapArbiter fresh(outer, dual_binding_config());
    RoundChallenge second;
    const auto second_nonce = nonce_bytes(0xC0);
    CHECK_OK(fresh.begin_round(round_keys(1), ByteView(second_nonce), second));
    const auto wrong_nonce = nonce_bytes(0xC1);
    const Bytes wrong_nonce_stream = peer_success_stream(
        second, outer, false, BindingLevel::EmskAndMsk, TEAP_VERSION_1, &wrong_nonce);
    CHECK_ERROR(NonceMismatch, fresh.process_peer_tlv_stream(wrong_nonce_stream, decision));
}

void test_state_machine_rejects_skip_and_double_begin() {
    SessionOuterContext outer = make_outer_context(0xB1);
    TeapArbiter arbiter(outer, dual_binding_config());

    const auto nonce = nonce_bytes(0xD0);
    Bytes arbitrary_binding = build_binding_tlv(nonce, CompoundKeys{}, outer);
    Bytes stream = encode_tlv(
        static_cast<std::uint16_t>(TlvType::IntermediateResult),
        encode_result_status(ResultStatus::Success), true);
    stream += arbitrary_binding;
    PeerArbitrationDecision decision;
    CHECK_ERROR(InvalidState, arbiter.process_peer_tlv_stream(stream, decision));

    TeapArbiter active_arbiter(outer, dual_binding_config());
    RoundChallenge challenge;
    CHECK_OK(active_arbiter.begin_round(round_keys(0), ByteView(nonce), challenge));
    RoundChallenge duplicate;
    CHECK_ERROR(InvalidState,
                active_arbiter.begin_round(round_keys(0), ByteView(nonce_bytes(0xD1)),
                                            duplicate));
}

void test_unknown_mandatory_tlv_blocks_state_machine() {
    SessionOuterContext outer = make_outer_context(0xC1);
    TeapArbiter arbiter(outer, dual_binding_config());
    RoundChallenge challenge;
    const auto nonce = nonce_bytes(0xE0);
    CHECK_OK(arbiter.begin_round(round_keys(0), ByteView(nonce), challenge));

    Bytes malicious = {0xA7, 0x0F, 0x00, 0x00};
    PeerArbitrationDecision decision;
    CHECK_ERROR(UnknownMandatoryTlv, arbiter.process_peer_tlv_stream(malicious, decision));
    CHECK(arbiter.failed());
}

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    TestFunction function;
};

const TestCase kTests[] = {
    {"sha256_hmac_vectors", test_sha256_and_hmac_vectors},
    {"tlv_codec_strict_parser", test_tlv_codec_and_strict_parser},
    {"basic_password_tlv", test_basic_password_tlv},
    {"packet_header_validation", test_packet_header_validation},
    {"fragment_reassembly", test_fragment_reassembly},
    {"multi_round_dual_binding_passes", test_multi_round_dual_binding_passes},
    {"mitm_spliced_binding_mac_mismatch", test_mitm_spliced_binding_mac_mismatch},
    {"compound_mac_binds_context", test_compound_mac_binds_outer_context_and_key},
    {"missing_binding_forged_result", test_missing_binding_with_forged_result_rejected},
    {"peer_intermediate_failure", test_peer_intermediate_failure_rejected},
    {"msk_only_downgrade_rejected", test_dual_binding_policy_rejects_msk_only_downgrade},
    {"received_version_downgrade", test_received_version_downgrade_rejected},
    {"nonce_replay_mismatch", test_nonce_replay_and_mismatch_rejected},
    {"state_skip_double_begin", test_state_machine_rejects_skip_and_double_begin},
    {"unknown_mandatory_tlv", test_unknown_mandatory_tlv_blocks_state_machine},
};

} // namespace

int main() {
    for (const TestCase& test : kTests) {
        const int before_failures = g_failures;
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        if (g_failures == before_failures) {
            std::cout << "[       OK ] " << test.name << '\n';
        } else {
            std::cout << "[  FAILED  ] " << test.name << '\n';
        }
    }

    std::cout << "\n" << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
