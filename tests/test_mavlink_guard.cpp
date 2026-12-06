#include "mavlink_guard/mavlink_guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using mavlink_guard::SecretKey;
using mavlink_guard::Signature;
using mavlink_guard::Status;

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

#define REQUIRE(condition)                                                    \
    do {                                                                      \
        if (!(condition)) {                                                   \
            throw TestFailure(std::string("CHECK failed: ") + #condition +    \
                              " at line " + std::to_string(__LINE__));        \
        }                                                                     \
    } while (false)

std::string to_hex(const std::uint8_t* data, std::size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result.push_back(digits[data[i] >> 4u]);
        result.push_back(digits[data[i] & 0x0Fu]);
    }
    return result;
}

std::string to_hex(const mavlink_guard::Sha256Digest& digest) {
    return to_hex(digest.data(), digest.size());
}

SecretKey test_key() {
    SecretKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(i + 1);
    }
    return key;
}

void append_le(std::vector<std::uint8_t>& bytes,
               std::uint64_t value,
               unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (8u * i)));
    }
}

void write_u16_le(std::vector<std::uint8_t>& bytes,
                  std::size_t offset,
                  std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8u);
}

struct FrameOptions {
    std::uint32_t msgid = 0x42u;
    std::vector<std::uint8_t> payload{0x10u, 0x20u, 0x30u};
    std::uint8_t crc_extra = 0xA5u;
    std::uint8_t seq = 7u;
    std::uint8_t sysid = 1u;
    std::uint8_t compid = 200u;
    std::uint8_t incompat_flags = 0u;
    std::uint8_t compat_flags = 0u;
    bool signed_frame = false;
    std::uint8_t link_id = 3u;
    std::uint64_t timestamp_10us = 1'000'000u;
    SecretKey key = test_key();
};

Signature make_signature(
    const SecretKey& key,
    const std::vector<std::uint8_t>& frame_without_signature,
    std::uint8_t link_id,
    std::uint64_t timestamp_10us) {
    std::vector<std::uint8_t> material;
    material.reserve(key.size() + frame_without_signature.size() + 7);
    material.insert(material.end(), key.begin(), key.end());
    material.insert(material.end(),
                    frame_without_signature.begin(),
                    frame_without_signature.end());
    material.push_back(link_id);
    append_le(material, timestamp_10us, 6);

    const mavlink_guard::Sha256Digest digest =
        mavlink_guard::sha256(material.data(), material.size());
    Signature signature{};
    std::copy_n(digest.begin(), signature.size(), signature.begin());
    return signature;
}

std::vector<std::uint8_t> build_frame(FrameOptions options) {
    std::vector<std::uint8_t> frame;
    frame.reserve(10 + options.payload.size() + 2 +
                  (options.signed_frame
                       ? mavlink_guard::kMavlinkV2SignatureSize
                       : 0));
    frame.push_back(mavlink_guard::kMavlinkV2Magic);
    frame.push_back(static_cast<std::uint8_t>(options.payload.size()));
    frame.push_back(options.incompat_flags);
    frame.push_back(options.compat_flags);
    frame.push_back(options.seq);
    frame.push_back(options.sysid);
    frame.push_back(options.compid);
    append_le(frame, options.msgid, 3);
    frame.insert(frame.end(), options.payload.begin(), options.payload.end());

    const std::size_t crc_offset = frame.size();
    append_le(frame, 0, 2);
    std::uint16_t crc =
        mavlink_guard::crc16_mavlink(frame.data(), crc_offset);
    crc = mavlink_guard::crc16_mavlink_accumulate(crc, options.crc_extra);
    write_u16_le(frame, crc_offset, crc);

    if (options.signed_frame) {
        const Signature signature =
            make_signature(options.key,
                           frame,
                           options.link_id,
                           options.timestamp_10us);
        frame.push_back(options.link_id);
        append_le(frame, options.timestamp_10us, 6);
        frame.insert(frame.end(), signature.begin(), signature.end());
    }

    return frame;
}

void require_status(const mavlink_guard::Result& result, Status expected) {
    if (result.status != expected) {
        throw TestFailure(std::string("expected status ") +
                          mavlink_guard::status_message(expected) +
                          ", got " +
                          mavlink_guard::status_message(result.status));
    }
}

void test_sha256_vectors() {
    const mavlink_guard::Sha256Digest empty =
        mavlink_guard::sha256(nullptr, 0);
    REQUIRE(to_hex(empty) ==
            "e3b0c44298fc1c149afbf4c8996fb924"
            "27ae41e4649b934ca495991b7852b855");

    const std::uint8_t abc[] = {'a', 'b', 'c'};
    REQUIRE(to_hex(mavlink_guard::sha256(abc, sizeof(abc))) ==
            "ba7816bf8f01cfea414140de5dae2223"
            "b00361a396177a9cb410ff61f20015ad");

    const std::uint8_t quick[] =
        "The quick brown fox jumps over the lazy dog";
    REQUIRE(to_hex(mavlink_guard::sha256(quick, sizeof(quick) - 1)) ==
            "d7a8fbb307d7809469ca9abcb0082e4f"
            "8d5651e46d3cdb762d02d0bf37c9e592");

    const std::string million_a(1'000'000u, 'a');
    REQUIRE(to_hex(mavlink_guard::sha256(
                reinterpret_cast<const std::uint8_t*>(million_a.data()),
                million_a.size())) ==
            "cdc76e5c9914fb9281a1c7e284d73e67"
            "f1809a48a497200e046d39ccc7112cd0");
}

void test_crc_vectors() {
    const std::uint8_t check[] = {
        '1', '2', '3', '4', '5', '6', '7', '8', '9'};
    REQUIRE(mavlink_guard::crc16_mavlink(check, sizeof(check)) == 0x6F91u);
    REQUIRE(mavlink_guard::crc16_x25(check, sizeof(check)) == 0x906Eu);

    const std::uint16_t incremental =
        mavlink_guard::crc16_mavlink_update(
            mavlink_guard::crc16_mavlink_update(0xFFFFu, check, 4),
            check + 4,
            sizeof(check) - 4);
    REQUIRE(incremental == 0x6F91u);
}

void test_parse_header() {
    FrameOptions options;
    options.msgid = 0x123456u;
    options.payload = {0xDEu, 0xADu, 0xBEu, 0xEFu};
    const std::vector<std::uint8_t> frame = build_frame(options);

    const mavlink_guard::Result result =
        mavlink_guard::parse_frame(frame.data(), frame.size());
    REQUIRE(result.ok());
    REQUIRE(result.frame.payload_len == 4);
    REQUIRE(result.frame.incompat_flags == 0);
    REQUIRE(result.frame.compat_flags == 0);
    REQUIRE(result.frame.seq == 7);
    REQUIRE(result.frame.sysid == 1);
    REQUIRE(result.frame.compid == 200);
    REQUIRE(result.frame.msgid == 0x123456u);
    REQUIRE(result.frame.checksum ==
            static_cast<std::uint16_t>(
                frame[result.frame.crc_offset] |
                (frame[result.frame.crc_offset + 1] << 8u)));
    REQUIRE(!result.frame.has_signature);
    REQUIRE(result.frame.frame_size == frame.size());
}

void test_structural_rejections() {
    const std::vector<std::uint8_t> valid = build_frame(FrameOptions{});

    require_status(mavlink_guard::parse_frame(valid.data(), 5),
                   Status::truncated_header);

    std::vector<std::uint8_t> bad_magic = valid;
    bad_magic[0] = 0xFEu;
    require_status(
        mavlink_guard::parse_frame(bad_magic.data(), bad_magic.size()),
        Status::bad_magic);

    std::vector<std::uint8_t> truncated = valid;
    truncated.pop_back();
    require_status(
        mavlink_guard::parse_frame(truncated.data(), truncated.size()),
        Status::truncated_frame);

    std::vector<std::uint8_t> trailing = valid;
    trailing.push_back(0);
    require_status(
        mavlink_guard::parse_frame(trailing.data(), trailing.size()),
        Status::trailing_bytes);

    require_status(mavlink_guard::parse_frame(nullptr, valid.size()),
                   Status::null_input);
}

void test_unsigned_frame_and_crc_extra() {
    FrameOptions options;
    options.msgid = 76u;
    options.crc_extra = 152u;
    options.payload = {0x01u, 0x02u, 0x03u, 0x04u};
    const std::vector<std::uint8_t> frame = build_frame(options);

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);

    const mavlink_guard::Result result =
        verifier.verify(frame.data(), frame.size(), 2'000'000u);
    REQUIRE(result.ok());
    REQUIRE(result.frame.msgid == 76u);

    REQUIRE(verifier.crc_extra(options.msgid).has_value());
    REQUIRE(*verifier.crc_extra(options.msgid) == 152u);
}

void test_crc_extra_missing_and_mismatch() {
    FrameOptions options;
    options.msgid = 33u;
    options.crc_extra = 11u;
    const std::vector<std::uint8_t> frame = build_frame(options);

    mavlink_guard::Verifier verifier;
    require_status(verifier.verify(frame.data(), frame.size(), 2'000'000u),
                   Status::crc_extra_unknown);

    verifier.set_crc_extra(options.msgid, 99u);
    require_status(verifier.verify(frame.data(), frame.size(), 2'000'000u),
                   Status::crc_mismatch);

    const mavlink_guard::Result explicit_extra =
        verifier.verify_with_crc_extra(frame.data(),
                                       frame.size(),
                                       2'000'000u,
                                       options.crc_extra);
    REQUIRE(explicit_extra.ok());
}

void test_signed_frame_round_trip() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 77u;
    options.crc_extra = 143u;
    options.payload = {0x05u, 0x00u, 0x00u, 0x00u, 0x7Fu};
    options.link_id = 9u;
    options.timestamp_10us = 1'234'567u;
    const std::vector<std::uint8_t> frame = build_frame(options);

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);

    const mavlink_guard::Result result =
        verifier.verify(frame.data(), frame.size(), 2'000'000u);
    REQUIRE(result.ok());
    REQUIRE(result.frame.has_signature);
    REQUIRE(result.frame.link_id == 9u);
    REQUIRE(result.frame.timestamp_10us == 1'234'567u);
    REQUIRE(verifier.last_timestamp(9u).has_value());
    REQUIRE(*verifier.last_timestamp(9u) == 1'234'567u);
}

void test_signature_mismatch_and_wrong_key() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 42u;
    options.crc_extra = 0x42u;
    const std::vector<std::uint8_t> frame = build_frame(options);

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);

    std::vector<std::uint8_t> tampered = frame;
    tampered.back() ^= 0x01u;
    require_status(
        verifier.verify(tampered.data(), tampered.size(), 2'000'000u),
        Status::signature_mismatch);

    SecretKey other_key = test_key();
    other_key[0] ^= 0xFFu;
    mavlink_guard::Verifier other_verifier;
    other_verifier.set_secret_key(other_key);
    other_verifier.set_crc_extra(options.msgid, options.crc_extra);
    require_status(
        other_verifier.verify(frame.data(), frame.size(), 2'000'000u),
        Status::signature_mismatch);
}

void test_replay_is_per_link() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 42u;
    options.crc_extra = 0x42u;
    options.link_id = 0u;
    options.timestamp_10us = 100u;
    const std::vector<std::uint8_t> first = build_frame(options);

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);
    REQUIRE(verifier.verify(first.data(), first.size(), 1'000u).ok());

    options.timestamp_10us = 100u;
    const std::vector<std::uint8_t> duplicate = build_frame(options);
    require_status(
        verifier.verify(duplicate.data(), duplicate.size(), 1'000u),
        Status::timestamp_replayed);

    options.timestamp_10us = 90u;
    const std::vector<std::uint8_t> older = build_frame(options);
    require_status(verifier.verify(older.data(), older.size(), 1'000u),
                   Status::timestamp_replayed);

    options.link_id = 1u;
    options.timestamp_10us = 50u;
    const std::vector<std::uint8_t> other_link = build_frame(options);
    REQUIRE(verifier.verify(other_link.data(), other_link.size(), 1'000u).ok());
    REQUIRE(*verifier.last_timestamp(0u) == 100u);
    REQUIRE(*verifier.last_timestamp(1u) == 50u);
}

void test_future_timestamp_window() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 42u;
    options.crc_extra = 0x42u;
    options.link_id = 2u;

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);

    options.timestamp_10us = 1'000u + mavlink_guard::kDefaultMaxFutureTicks;
    const std::vector<std::uint8_t> at_limit = build_frame(options);
    REQUIRE(verifier.verify(at_limit.data(), at_limit.size(), 1'000u).ok());

    options.link_id = 3u;
    options.timestamp_10us =
        1'000u + mavlink_guard::kDefaultMaxFutureTicks + 1u;
    const std::vector<std::uint8_t> too_far = build_frame(options);
    require_status(verifier.verify(too_far.data(), too_far.size(), 1'000u),
                   Status::timestamp_in_future);
    REQUIRE(!verifier.last_timestamp(3u).has_value());
}

void test_required_signature_and_stripping() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 76u;
    options.crc_extra = 152u;
    options.payload = {0x01u, 0x02u, 0x03u};
    const std::vector<std::uint8_t> signed_frame = build_frame(options);

    std::vector<std::uint8_t> stripped = signed_frame;
    stripped[2] = 0;
    stripped.resize(stripped.size() -
                    mavlink_guard::kMavlinkV2SignatureSize);
    const std::size_t crc_offset = stripped.size() - 2;
    std::uint16_t crc =
        mavlink_guard::crc16_mavlink(stripped.data(), crc_offset);
    crc = mavlink_guard::crc16_mavlink_accumulate(crc, options.crc_extra);
    write_u16_le(stripped, crc_offset, crc);

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);
    verifier.require_signature(options.msgid);

    require_status(verifier.verify(stripped.data(),
                                   stripped.size(),
                                   2'000'000u),
                   Status::signature_required);

    REQUIRE(verifier
                .verify(signed_frame.data(),
                        signed_frame.size(),
                        2'000'000u)
                .ok());
}

void test_unknown_incompat_flags() {
    FrameOptions options;
    options.compat_flags = 0xA0u;
    options.incompat_flags = 0x02u;
    const std::vector<std::uint8_t> frame = build_frame(options);

    require_status(mavlink_guard::parse_frame(frame.data(), frame.size()),
                   Status::unsupported_incompat_flags);
}

void test_cross_link_signature_reuse() {
    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 42u;
    options.crc_extra = 0x42u;
    options.link_id = 5u;
    options.timestamp_10us = 500u;
    const std::vector<std::uint8_t> frame = build_frame(options);

    std::vector<std::uint8_t> reused = frame;
    const std::size_t link_offset =
        mavlink_guard::kMavlinkV2HeaderSize + options.payload.size() + 2;
    reused[link_offset] = 6u;

    mavlink_guard::Verifier verifier;
    verifier.set_secret_key(test_key());
    verifier.set_crc_extra(options.msgid, options.crc_extra);
    require_status(verifier.verify(reused.data(), reused.size(), 1'000u),
                   Status::signature_mismatch);
}

void test_key_configuration_and_missing_key() {
    mavlink_guard::Verifier verifier;
    const std::uint8_t short_key[8] = {};
    REQUIRE(!verifier.set_secret_key(short_key, sizeof(short_key)));
    REQUIRE(!verifier.has_secret_key());

    FrameOptions options;
    options.signed_frame = true;
    options.incompat_flags = mavlink_guard::kMavlinkIflagSigned;
    options.msgid = 42u;
    options.crc_extra = 0x42u;
    const std::vector<std::uint8_t> frame = build_frame(options);
    verifier.set_crc_extra(options.msgid, options.crc_extra);

    require_status(verifier.verify(frame.data(), frame.size(), 1'000u),
                   Status::key_not_configured);

    REQUIRE(verifier.set_secret_key(test_key()));
    REQUIRE(verifier.has_secret_key());
    verifier.clear_secret_key();
    REQUIRE(!verifier.has_secret_key());
}

void test_fixed_signature_vector() {
    SecretKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(i);
    }

    std::vector<std::uint8_t> frame = {
        0xFDu, 2u, 0x01u, 0u, 1u, 2u, 3u,
        0x03u, 0x02u, 0x01u, 0xAAu, 0x55u,
    };
    std::uint16_t crc =
        mavlink_guard::crc16_mavlink(frame.data(), frame.size());
    crc = mavlink_guard::crc16_mavlink_accumulate(crc, 0x11u);
    append_le(frame, crc, 2);

    const std::uint8_t link_id = 4u;
    const std::uint64_t timestamp = 0x010203040506ULL;
    const Signature signature =
        make_signature(key, frame, link_id, timestamp);
    frame.push_back(link_id);
    append_le(frame, timestamp, 6);
    frame.insert(frame.end(), signature.begin(), signature.end());

    REQUIRE(to_hex(frame.data(), frame.size()) ==
            "fd020100010203030201aa55942b"
            "04060504030201b025aa30e676");

    mavlink_guard::Verifier verifier(key);
    verifier.set_crc_extra(0x010203u, 0x11u);
    const mavlink_guard::Result result =
        verifier.verify(frame.data(), frame.size(), 0x010203040506ULL);
    REQUIRE(result.ok());
}

struct TestCase {
    const char* name;
    std::function<void()> run;
};

}  // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"sha256 vectors", test_sha256_vectors},
        {"crc vectors", test_crc_vectors},
        {"parse header", test_parse_header},
        {"structural rejections", test_structural_rejections},
        {"unsigned frame and CRC_EXTRA", test_unsigned_frame_and_crc_extra},
        {"CRC_EXTRA missing and mismatch",
         test_crc_extra_missing_and_mismatch},
        {"signed frame round trip", test_signed_frame_round_trip},
        {"signature mismatch and wrong key",
         test_signature_mismatch_and_wrong_key},
        {"replay is per link", test_replay_is_per_link},
        {"future timestamp window", test_future_timestamp_window},
        {"required signature and stripping",
         test_required_signature_and_stripping},
        {"unknown incompat flags", test_unknown_incompat_flags},
        {"cross-link signature reuse", test_cross_link_signature_reuse},
        {"key configuration", test_key_configuration_and_missing_key},
        {"fixed signature vector", test_fixed_signature_vector},
    };

    int failures = 0;
    for (const TestCase& test : tests) {
        try {
            test.run();
            std::cout << "PASS: " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL: " << test.name << ": " << error.what()
                      << '\n';
        }
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << tests.size() << " tests passed\n";
    return 0;
}
