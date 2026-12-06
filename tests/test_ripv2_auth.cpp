#include "ripv2_auth/byte_order.hpp"
#include "ripv2_auth/hmac_sha256.hpp"
#include "ripv2_auth/ripv2_auth.hpp"
#include "ripv2_auth/sha256.hpp"

#include <exception>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace ripauth;

namespace {

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        test_cases().push_back({name, function});
    }
};

int check_failures = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                       \
        if (!(condition)) {                                                                   \
            ++check_failures;                                                                  \
            std::cerr << "CHECK failed: " #condition << " at " << __FILE__ << ':'             \
                      << __LINE__ << '\n';                                                     \
        }                                                                                      \
    } while (false)

#define TEST_CASE(name)                                                                        \
    static void name();                                                                        \
    static const TestRegistrar registrar_##name(#name, name);                                  \
    static void name()

std::vector<uint8_t> hex_decode(const std::string& hex) {
    auto value_of = [](char character) -> int {
        if (character >= '0' && character <= '9') return character - '0';
        if (character >= 'a' && character <= 'f') return character - 'a' + 10;
        if (character >= 'A' && character <= 'F') return character - 'A' + 10;
        return -1;
    };

    std::vector<uint8_t> bytes;
    bytes.reserve(hex.size() / 2);
    for (size_t index = 0; index + 1 < hex.size(); index += 2) {
        const int high = value_of(hex[index]);
        const int low = value_of(hex[index + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("invalid hexadecimal test vector");
        }
        bytes.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return bytes;
}

KeyRecord make_key(uint8_t key_id,
                   const std::string& secret,
                   int64_t accept_start = 0,
                   int64_t accept_end = std::numeric_limits<int64_t>::max()) {
    KeyRecord key;
    key.key_id = key_id;
    key.secret.assign(secret.begin(), secret.end());
    key.accept_start_seconds = accept_start;
    key.accept_end_seconds = accept_end;
    return key;
}

std::vector<RouteEntry> sample_routes() {
    return {RouteEntry{2, 0, 0x0A000000U, 0xFFFFFF00U, 0U, 1U}};
}

VerificationOptions make_options(int64_t now_seconds = 0,
                                 int64_t silence_timeout = 300) {
    VerificationOptions options;
    options.now_seconds = now_seconds;
    options.replay_policy.silence_timeout_seconds = silence_timeout;
    return options;
}

std::vector<uint8_t> make_cleartext_frame(const std::string& password) {
    std::vector<uint8_t> frame(kRipHeaderSize + kRipAuthDescriptorSize, 0);
    frame[0] = kRipCommandResponse;
    frame[1] = kRipVersion2;
    store_be16(frame.data() + kRipHeaderSize + 0, kRipAuthenticationFamily);
    store_be16(frame.data() + kRipHeaderSize + 2, kRipAuthTypeSimplePassword);
    for (size_t index = 0; index < password.size() && index < 16; ++index) {
        frame[kRipHeaderSize + 4 + index] = static_cast<uint8_t>(password[index]);
    }
    return frame;
}

std::vector<uint8_t> make_unsigned_route_frame() {
    std::vector<uint8_t> frame;
    frame.push_back(kRipCommandResponse);
    frame.push_back(kRipVersion2);
    frame.push_back(0);
    frame.push_back(0);
    const RouteEntry route = sample_routes()[0];
    uint8_t route_bytes[kRipRouteEntrySize];
    route.encode(route_bytes);
    frame.insert(frame.end(), route_bytes, route_bytes + sizeof(route_bytes));
    return frame;
}

const char* kExpectedDigestKey1 =
    "b8ef4ce01b8a05ce419169033efff660425b662705b3292a5b78dd52779c0352";
const char* kExpectedDigestKey2 =
    "176f92c859d959d8bcbb183047c269dfd7bb2cad3799d8698e33c91d5e5d4cdf";
const char* kExpectedDigestLongKey =
    "9efbb51c626249ef86e582f879e96bb1f90c36afcb5b1f29bba625b71290edb5";

std::vector<uint8_t> valid_key1_wire() {
    return build_authenticated_frame(make_key(1, "ripv2-rfc4822-key-001"), 1,
                                     sample_routes());
}

}  // namespace

TEST_CASE(sha256_and_hmac_known_vectors) {
    const uint8_t abc[] = {'a', 'b', 'c'};
    CHECK(to_hex(Sha256::hash(abc, sizeof(abc))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const uint8_t empty[] = {0};
    CHECK(to_hex(Sha256::hash(empty, 0)) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const std::vector<uint8_t> hmac_key(20, 0x0B);
    const std::string hmac_data = "Hi There";
    const Sha256Digest hmac_digest =
        hmac_sha256(hmac_key, std::vector<uint8_t>(hmac_data.begin(), hmac_data.end()));
    CHECK(to_hex(hmac_digest) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    const std::vector<uint8_t> long_hmac_key(131, 0xAA);
    const std::string long_hmac_data =
        "Test Using Larger Than Block-Size Key - Hash Key First";
    const Sha256Digest long_hmac_digest = hmac_sha256(
        long_hmac_key, std::vector<uint8_t>(long_hmac_data.begin(), long_hmac_data.end()));
    CHECK(to_hex(long_hmac_digest) ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    const std::vector<uint8_t> apad = rfc4822_apad_sha256();
    CHECK(apad.size() == 32U);
    CHECK(to_hex(apad.data(), apad.size()) ==
          "878fe1f3878fe1f3878fe1f3878fe1f3878fe1f3878fe1f3878fe1f3878fe1f3");
}

TEST_CASE(rfc4822_fixed_wire_vectors_and_parse) {
    const KeyRecord key1 = make_key(1, "ripv2-rfc4822-key-001");
    const std::vector<uint8_t> generated =
        build_authenticated_frame(key1, 1, sample_routes());

    CHECK(generated.size() == 80U);
    CHECK(hex_decode(kExpectedDigestKey1).size() == kRipHmacSha256Length);
    CHECK(to_hex(generated.data() + generated.size() - kRipHmacSha256Length,
                 kRipHmacSha256Length) == kExpectedDigestKey1);

    ParseResult parsed = parse_ripv2_authenticated_frame(generated);
    CHECK(parsed.ok());
    CHECK(parsed.frame.command == kRipCommandResponse);
    CHECK(parsed.frame.version == kRipVersion2);
    CHECK(parsed.frame.authentication.rip_packet_length == 44U);
    CHECK(parsed.frame.authentication.key_id == 1U);
    CHECK(parsed.frame.authentication.auth_data_length == 32U);
    CHECK(parsed.frame.authentication.sequence_number == 1U);
    CHECK(parsed.frame.trailer_marker_offset == 44U);
    CHECK(parsed.frame.digest_offset == 48U);
    CHECK(parsed.frame.routes.size() == 1U);
    CHECK(parsed.frame.routes[0].address_family == 2U);
    CHECK(parsed.frame.routes[0].address == 0x0A000000U);
    CHECK(parsed.frame.routes[0].subnet_mask == 0xFFFFFF00U);
    CHECK(parsed.frame.routes[0].metric == 1U);
    CHECK(to_hex(parsed.frame.digest) == kExpectedDigestKey1);

    const KeyRecord key2 = make_key(2, "ripv2-rfc4822-key-002");
    const std::vector<uint8_t> generated_key2 =
        build_authenticated_frame(key2, 2, sample_routes());
    CHECK(to_hex(generated_key2.data() + generated_key2.size() - kRipHmacSha256Length,
                 kRipHmacSha256Length) == kExpectedDigestKey2);

    const KeyRecord long_key =
        make_key(7, "another-key-with-length-greater-than-block-size-0123456789abcdef");
    const std::vector<uint8_t> generated_long_key =
        build_authenticated_frame(long_key, 0xFFFFFFFEU, sample_routes());
    CHECK(to_hex(generated_long_key.data() + generated_long_key.size() -
                     kRipHmacSha256Length,
                 kRipHmacSha256Length) == kExpectedDigestLongKey);
}

TEST_CASE(service_accepts_fixed_vector_and_exposes_route) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "ripv2-rfc4822-key-001"));

    const std::vector<uint8_t> wire = valid_key1_wire();
    const Ipv4Address source(192, 0, 2, 1);
    const VerificationResult result =
        service.verify_frame("eth0", source, wire, make_options(0));

    CHECK(result.ok());
    CHECK(result.status == FrameStatus::Ok);
    CHECK(result.key != nullptr);
    CHECK(result.key->key_id == 1U);
    CHECK(result.frame.routes.size() == 1U);
    CHECK(result.replay_decision == ReplayDecision::Accepted);

    uint32_t stored_sequence = 0;
    CHECK(service.replay_state().last_sequence(NeighborKey{"eth0", source}, stored_sequence));
    CHECK(stored_sequence == 1U);
}

TEST_CASE(multi_key_accept_window_rotation) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "old-secret", 0, 100));
    service.key_ring().add_key("eth0", make_key(2, "new-secret", 50, 150));

    const Ipv4Address source(192, 0, 2, 10);
    const KeyRecord old_key = make_key(1, "old-secret", 0, 100);
    const KeyRecord new_key = make_key(2, "new-secret", 50, 150);

    const std::vector<uint8_t> old_at_40 = build_authenticated_frame(old_key, 1, sample_routes());
    CHECK(service.verify_frame("eth0", source, old_at_40, make_options(40)).ok());

    const std::vector<uint8_t> old_at_60 = build_authenticated_frame(old_key, 2, sample_routes());
    CHECK(service.verify_frame("eth0", source, old_at_60, make_options(60)).ok());

    const std::vector<uint8_t> new_at_60 = build_authenticated_frame(new_key, 3, sample_routes());
    const VerificationResult overlap_result =
        service.verify_frame("eth0", source, new_at_60, make_options(60));
    CHECK(overlap_result.ok());
    CHECK(overlap_result.key->key_id == 2U);

    const std::vector<uint8_t> new_at_120 = build_authenticated_frame(new_key, 4, sample_routes());
    CHECK(service.verify_frame("eth0", source, new_at_120, make_options(120)).ok());

    const std::vector<uint8_t> old_after_end =
        build_authenticated_frame(old_key, 5, sample_routes());
    const VerificationResult expired_old =
        service.verify_frame("eth0", source, old_after_end, make_options(101));
    CHECK(!expired_old.ok());
    CHECK(expired_old.status == FrameStatus::KeyWindowClosed);

    RipAuthService future_service;
    future_service.key_ring().add_key("eth0", make_key(2, "new-secret", 50, 150));
    const VerificationResult not_yet_valid =
        future_service.verify_frame("eth0", source, new_at_60, make_options(49));
    CHECK(!not_yet_valid.ok());
    CHECK(not_yet_valid.status == FrameStatus::KeyWindowClosed);

    RipAuthService boundary_service;
    boundary_service.key_ring().add_key("eth0", make_key(1, "old-secret", 0, 100));
    const VerificationResult end_boundary =
        boundary_service.verify_frame("eth0", source, old_at_40, make_options(100));
    CHECK(end_boundary.ok());
}

TEST_CASE(replay_duplicate_rollback_and_source_isolation) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "replay-secret"));
    service.key_ring().add_key("eth1", make_key(1, "replay-secret"));

    const Ipv4Address source_a(192, 0, 2, 1);
    const Ipv4Address source_b(192, 0, 2, 2);
    const KeyRecord key = make_key(1, "replay-secret");

    const std::vector<uint8_t> sequence_one = build_authenticated_frame(key, 1, sample_routes());
    const std::vector<uint8_t> sequence_two = build_authenticated_frame(key, 2, sample_routes());
    const std::vector<uint8_t> sequence_one_again =
        build_authenticated_frame(key, 1, sample_routes());

    CHECK(service.verify_frame("eth0", source_a, sequence_one, make_options(0)).ok());

    const VerificationResult immediate_replay =
        service.verify_frame("eth0", source_a, sequence_one, make_options(1));
    CHECK(!immediate_replay.ok());
    CHECK(immediate_replay.status == FrameStatus::SequenceDuplicate);

    CHECK(service.verify_frame("eth0", source_a, sequence_two, make_options(2)).ok());

    const VerificationResult duplicate_two =
        service.verify_frame("eth0", source_a, sequence_two, make_options(3));
    CHECK(!duplicate_two.ok());
    CHECK(duplicate_two.status == FrameStatus::SequenceDuplicate);

    const VerificationResult rollback_one =
        service.verify_frame("eth0", source_a, sequence_one_again, make_options(4));
    CHECK(!rollback_one.ok());
    CHECK(rollback_one.status == FrameStatus::SequenceRollback);

    const VerificationResult other_source =
        service.verify_frame("eth0", source_b, sequence_one, make_options(0));
    CHECK(other_source.ok());

    const VerificationResult other_source_replay =
        service.verify_frame("eth0", source_b, sequence_one, make_options(1));
    CHECK(!other_source_replay.ok());
    CHECK(other_source_replay.status == FrameStatus::SequenceDuplicate);

    const VerificationResult other_interface =
        service.verify_frame("eth1", source_a, sequence_one, make_options(0));
    CHECK(other_interface.ok());

    const NeighborKey neighbor_a{"eth0", source_a};
    uint32_t last_sequence = 0;
    CHECK(service.replay_state().last_sequence(neighbor_a, last_sequence));
    CHECK(last_sequence == 2U);
}

TEST_CASE(sequence_wrap_around_uint32_boundary) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "wrap-secret"));
    const Ipv4Address source(10, 0, 0, 7);
    const KeyRecord key = make_key(1, "wrap-secret");

    const std::vector<uint8_t> near_max =
        build_authenticated_frame(key, 0xFFFFFFFEU, sample_routes());
    const std::vector<uint8_t> max_sequence =
        build_authenticated_frame(key, std::numeric_limits<uint32_t>::max(), sample_routes());
    const std::vector<uint8_t> wrapped_zero = build_authenticated_frame(key, 0, sample_routes());

    CHECK(service.verify_frame("eth0", source, near_max, make_options(0)).ok());
    CHECK(service.verify_frame("eth0", source, max_sequence, make_options(1)).ok());
    CHECK(service.verify_frame("eth0", source, wrapped_zero, make_options(2)).ok());

    const VerificationResult zero_replay =
        service.verify_frame("eth0", source, wrapped_zero, make_options(3));
    CHECK(!zero_replay.ok());
    CHECK(zero_replay.status == FrameStatus::SequenceDuplicate);

    const std::vector<uint8_t> after_wrap = build_authenticated_frame(key, 1, sample_routes());
    CHECK(service.verify_frame("eth0", source, after_wrap, make_options(4)).ok());
}

TEST_CASE(long_silence_initialization_boundary) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "silence-secret"));
    const Ipv4Address source(172, 16, 0, 9);
    const KeyRecord key = make_key(1, "silence-secret");

    const std::vector<uint8_t> old_high = build_authenticated_frame(key, 100, sample_routes());
    const std::vector<uint8_t> recent_high = build_authenticated_frame(key, 101, sample_routes());
    CHECK(service.verify_frame("eth0", source, old_high, make_options(0, 10)).ok());
    CHECK(service.verify_frame("eth0", source, recent_high, make_options(5, 10)).ok());

    const std::vector<uint8_t> stale_lower = build_authenticated_frame(key, 50, sample_routes());
    const VerificationResult silent_lower =
        service.verify_frame("eth0", source, stale_lower, make_options(100, 10));
    CHECK(!silent_lower.ok());
    CHECK(silent_lower.status == FrameStatus::SequenceRollback);

    const std::vector<uint8_t> restart_zero = build_authenticated_frame(key, 0, sample_routes());
    const VerificationResult restart_accepted =
        service.verify_frame("eth0", source, restart_zero, make_options(101, 10));
    CHECK(restart_accepted.ok());

    const VerificationResult restart_zero_replay =
        service.verify_frame("eth0", source, restart_zero, make_options(102, 10));
    CHECK(!restart_zero_replay.ok());
    CHECK(restart_zero_replay.status == FrameStatus::SequenceDuplicate);

    const std::vector<uint8_t> after_restart = build_authenticated_frame(key, 1, sample_routes());
    CHECK(service.verify_frame("eth0", source, after_restart, make_options(103, 10)).ok());

    RipAuthService reset_service;
    reset_service.key_ring().add_key("eth0", make_key(1, "silence-secret"));
    VerificationOptions reset_options = make_options(100, 10);
    reset_options.replay_policy.reset_after_timeout = true;
    CHECK(reset_service.verify_frame("eth0", source, old_high, make_options(0, 10)).ok());
    const std::vector<uint8_t> arbitrary_new_baseline =
        build_authenticated_frame(key, 42, sample_routes());
    CHECK(reset_service.verify_frame("eth0", source, arbitrary_new_baseline, reset_options).ok());
}

TEST_CASE(plaintext_authentication_is_blocked) {
    const std::vector<uint8_t> plaintext = make_cleartext_frame("router-password");
    ParseResult parsed = parse_ripv2_authenticated_frame(plaintext);
    CHECK(!parsed.ok());
    CHECK(parsed.status == FrameStatus::CleartextPasswordRejected);
    CHECK(parsed.message.find("type 2") != std::string::npos);

    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(2, "unused-key"));
    const VerificationResult verified =
        service.verify_frame("eth0", Ipv4Address(192, 0, 2, 3), plaintext, make_options(0));
    CHECK(!verified.ok());
    CHECK(verified.status == FrameStatus::CleartextPasswordRejected);
}

TEST_CASE(unsigned_and_stripped_authentication_are_rejected) {
    const std::vector<uint8_t> unsigned_frame = make_unsigned_route_frame();

    ParseResult unsigned_parsed = parse_ripv2_authenticated_frame(unsigned_frame);
    CHECK(!unsigned_parsed.ok());
    CHECK(unsigned_parsed.status == FrameStatus::MissingAuthenticationDescriptor);

    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "ripv2-rfc4822-key-001"));
    VerificationResult unsigned_verified = service.verify_frame(
        "eth0", Ipv4Address(192, 0, 2, 1), unsigned_frame, make_options(0));
    CHECK(!unsigned_verified.ok());
    CHECK(unsigned_verified.status == FrameStatus::MissingAuthenticationDescriptor);

    const std::vector<uint8_t> valid = valid_key1_wire();
    std::vector<uint8_t> stripped;
    stripped.insert(stripped.end(), valid.begin(), valid.begin() + 4);
    stripped.insert(stripped.end(), valid.begin() + 24, valid.begin() + 44);
    CHECK(stripped.size() == 24U);

    ParseResult stripped_parsed = parse_ripv2_authenticated_frame(stripped);
    CHECK(!stripped_parsed.ok());
    CHECK(stripped_parsed.status == FrameStatus::MissingAuthenticationDescriptor);

    VerificationResult stripped_verified = service.verify_frame(
        "eth0", Ipv4Address(192, 0, 2, 1), stripped, make_options(0));
    CHECK(!stripped_verified.ok());
    CHECK(stripped_verified.status == FrameStatus::MissingAuthenticationDescriptor);
}

TEST_CASE(length_and_trailer_tampering_is_rejected) {
    const std::vector<uint8_t> valid = valid_key1_wire();

    std::vector<uint8_t> length_added = valid;
    store_be16(length_added.data() + 8, 64);
    ParseResult length_added_parsed = parse_ripv2_authenticated_frame(length_added);
    CHECK(!length_added_parsed.ok());
    CHECK(length_added_parsed.status == FrameStatus::FrameLengthMismatch);

    std::vector<uint8_t> length_removed = valid;
    store_be16(length_removed.data() + 8, 24);
    ParseResult length_removed_parsed = parse_ripv2_authenticated_frame(length_removed);
    CHECK(!length_removed_parsed.ok());
    CHECK(length_removed_parsed.status == FrameStatus::UnexpectedTrailingBytes);

    std::vector<uint8_t> unaligned_length = valid;
    store_be16(unaligned_length.data() + 8, 45);
    CHECK(parse_ripv2_authenticated_frame(unaligned_length).status ==
          FrameStatus::InvalidPacketLength);

    std::vector<uint8_t> bad_auth_length = valid;
    bad_auth_length[11] = 31;
    CHECK(parse_ripv2_authenticated_frame(bad_auth_length).status ==
          FrameStatus::InvalidAuthDataLength);

    std::vector<uint8_t> truncated_digest = valid;
    truncated_digest.pop_back();
    CHECK(parse_ripv2_authenticated_frame(truncated_digest).status ==
          FrameStatus::FrameLengthMismatch);

    std::vector<uint8_t> appended_route = valid;
    RouteEntry extra_route{2, 0, 0xC0A80100U, 0xFFFFFF00U, 0U, 15U};
    uint8_t route_bytes[kRipRouteEntrySize];
    extra_route.encode(route_bytes);
    appended_route.insert(appended_route.end(), route_bytes, route_bytes + sizeof(route_bytes));
    CHECK(parse_ripv2_authenticated_frame(appended_route).status ==
          FrameStatus::UnexpectedTrailingBytes);

    std::vector<uint8_t> bad_marker_tag = valid;
    bad_marker_tag[47] = 0x02;
    CHECK(parse_ripv2_authenticated_frame(bad_marker_tag).status ==
          FrameStatus::InvalidAuthTrailerMarker);

    std::vector<uint8_t> nested_auth_family = valid;
    store_be16(nested_auth_family.data() + 24, kRipAuthenticationFamily);
    CHECK(parse_ripv2_authenticated_frame(nested_auth_family).status ==
          FrameStatus::UnexpectedAuthenticationFamily);
}

TEST_CASE(cryptographic_tampering_and_unknown_key_fail_closed) {
    RipAuthService service;
    service.key_ring().add_key("eth0", make_key(1, "ripv2-rfc4822-key-001"));
    const Ipv4Address source(192, 0, 2, 1);
    const std::vector<uint8_t> valid = valid_key1_wire();

    std::vector<uint8_t> route_tampered = valid;
    route_tampered[30] ^= 0x01U;
    VerificationResult route_result =
        service.verify_frame("eth0", source, route_tampered, make_options(0));
    CHECK(!route_result.ok());
    CHECK(route_result.status == FrameStatus::SignatureMismatch);

    std::vector<uint8_t> sequence_tampered = valid;
    sequence_tampered[12] ^= 0x01U;
    VerificationResult sequence_result =
        service.verify_frame("eth0", source, sequence_tampered, make_options(0));
    CHECK(!sequence_result.ok());
    CHECK(sequence_result.status == FrameStatus::SignatureMismatch);

    std::vector<uint8_t> digest_tampered = valid;
    digest_tampered[48] ^= 0x01U;
    VerificationResult digest_result =
        service.verify_frame("eth0", source, digest_tampered, make_options(0));
    CHECK(!digest_result.ok());
    CHECK(digest_result.status == FrameStatus::SignatureMismatch);

    RipAuthService unknown_key_service;
    unknown_key_service.key_ring().add_key("eth0", make_key(2, "other-secret"));
    VerificationResult unknown_result =
        unknown_key_service.verify_frame("eth0", source, valid, make_options(0));
    CHECK(!unknown_result.ok());
    CHECK(unknown_result.status == FrameStatus::UnknownKeyId);

    VerificationOptions replay_disabled = make_options(0);
    replay_disabled.enforce_replay = false;
    RipAuthService replay_service;
    replay_service.key_ring().add_key("eth0", make_key(1, "ripv2-rfc4822-key-001"));
    CHECK(replay_service.verify_frame("eth0", source, valid, replay_disabled).ok());
    CHECK(replay_service.verify_frame("eth0", source, valid, replay_disabled).ok());
}

int main() {
    int failed_cases = 0;
    for (const TestCase& test_case : test_cases()) {
        const int failures_before = check_failures;
        try {
            test_case.function();
        } catch (const std::exception& exception) {
            ++failed_cases;
            std::cerr << "[FAIL] " << test_case.name << ": " << exception.what() << '\n';
            continue;
        }
        if (check_failures > failures_before) {
            std::cerr << "[FAIL] " << test_case.name << " had assertion failures\n";
            ++failed_cases;
        } else {
            std::cout << "[PASS] " << test_case.name << '\n';
        }
    }

    std::cout << test_cases().size() << " test cases, " << check_failures
              << " failed checks, " << failed_cases << " failed cases\n";
    return (failed_cases != 0 || check_failures != 0) ? 1 : 0;
}
