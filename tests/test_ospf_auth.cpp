#include "ospf_crypto/hmac_sha256.h"
#include "ospf_crypto/ospf_auth.h"
#include "ospf_crypto/sha256.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool condition, const char* expression, int line)
{
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check_impl((expression), #expression, __LINE__)
#define CHECK_ERROR(result, expected) \
    check_impl((result).error == (expected), #result ".error == " #expected, __LINE__)

using TimePoint = ospf::TimePoint;

TimePoint at(int seconds)
{
    return TimePoint(std::chrono::seconds(seconds));
}

std::vector<std::uint8_t> from_hex(std::string_view text)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        auto nibble = [](char value) -> std::uint8_t {
            if (value >= '0' && value <= '9') {
                return static_cast<std::uint8_t>(value - '0');
            }
            if (value >= 'a' && value <= 'f') {
                return static_cast<std::uint8_t>(value - 'a' + 10);
            }
            if (value >= 'A' && value <= 'F') {
                return static_cast<std::uint8_t>(value - 'A' + 10);
            }
            return 0;
        };
        bytes.push_back(static_cast<std::uint8_t>((nibble(text[i]) << 4u) |
                                                  nibble(text[i + 1])));
    }
    return bytes;
}

template <std::size_t N>
bool digest_matches(const std::array<std::uint8_t, N>& digest, std::string_view expected)
{
    const auto expected_bytes = from_hex(expected);
    return std::equal(digest.begin(), digest.end(), expected_bytes.begin(),
                      expected_bytes.end());
}

bool trailer_matches(const std::vector<std::uint8_t>& packet, std::string_view expected)
{
    if (packet.size() < ospf::kSha256DigestSize) {
        return false;
    }
    const auto expected_bytes = from_hex(expected);
    return std::equal(packet.end() - static_cast<std::ptrdiff_t>(expected_bytes.size()),
                      packet.end(), expected_bytes.begin(), expected_bytes.end());
}

void write_be16(std::vector<std::uint8_t>& packet, std::size_t offset, std::uint16_t value)
{
    packet[offset] = static_cast<std::uint8_t>(value >> 8u);
    packet[offset + 1] = static_cast<std::uint8_t>(value);
}

void write_be32(std::vector<std::uint8_t>& packet, std::size_t offset, std::uint32_t value)
{
    packet[offset] = static_cast<std::uint8_t>(value >> 24u);
    packet[offset + 1] = static_cast<std::uint8_t>(value >> 16u);
    packet[offset + 2] = static_cast<std::uint8_t>(value >> 8u);
    packet[offset + 3] = static_cast<std::uint8_t>(value);
}

std::uint16_t read_be16(const std::vector<std::uint8_t>& packet, std::size_t offset)
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(packet[offset]) << 8u) | packet[offset + 1]);
}

std::uint32_t read_be32(const std::vector<std::uint8_t>& packet, std::size_t offset)
{
    return (static_cast<std::uint32_t>(packet[offset]) << 24u) |
           (static_cast<std::uint32_t>(packet[offset + 1]) << 16u) |
           (static_cast<std::uint32_t>(packet[offset + 2]) << 8u) |
           static_cast<std::uint32_t>(packet[offset + 3]);
}

void append_lls(std::vector<std::uint8_t>& packet, bool malformed_tlv = false)
{
    const std::size_t offset = packet.size();
    packet.resize(offset + 16, 0);
    write_be16(packet, offset, 4);
    write_be16(packet, offset + 2, 1);
    write_be16(packet, offset + 4, malformed_tlv ? 12 : 8);
    for (std::size_t i = 0; i < 8; ++i) {
        packet[offset + 6 + i] = static_cast<std::uint8_t>(0xa0u + i);
    }
}

std::vector<std::uint8_t> make_hello(std::uint32_t router_id, std::uint32_t area_id,
                                     bool with_lls, bool malformed_lls = false)
{
    std::vector<std::uint8_t> packet(34, 0);
    packet[0] = 2;
    packet[1] = static_cast<std::uint8_t>(ospf::PacketType::Hello);
    write_be16(packet, 2, 34);
    write_be32(packet, 4, router_id);
    write_be32(packet, 8, area_id);
    write_be32(packet, 24, 0xffffffffu);
    write_be16(packet, 28, 10);
    write_be16(packet, 30, 40);
    packet[32] = 1;
    packet[33] = 0x02u | (with_lls ? ospf::kLlsOptionBit : 0u);
    if (with_lls) {
        append_lls(packet, malformed_lls);
    }
    return packet;
}

std::vector<std::uint8_t> make_dbd(std::uint32_t router_id, std::uint32_t area_id,
                                   bool with_lls)
{
    std::vector<std::uint8_t> packet(32, 0);
    packet[0] = 2;
    packet[1] = static_cast<std::uint8_t>(ospf::PacketType::DatabaseDescription);
    write_be16(packet, 2, 32);
    write_be32(packet, 4, router_id);
    write_be32(packet, 8, area_id);
    write_be16(packet, 24, 1500);
    packet[26] = 0x42u | (with_lls ? ospf::kLlsOptionBit : 0u);
    packet[27] = 0x07;
    write_be32(packet, 28, 1);
    if (with_lls) {
        append_lls(packet);
    }
    return packet;
}

std::vector<std::uint8_t> make_lsu(std::uint32_t router_id, std::uint32_t area_id)
{
    std::vector<std::uint8_t> packet(28, 0);
    packet[0] = 2;
    packet[1] = static_cast<std::uint8_t>(ospf::PacketType::LinkStateUpdate);
    write_be16(packet, 2, 28);
    write_be32(packet, 4, router_id);
    write_be32(packet, 8, area_id);
    write_be32(packet, 24, 0);
    return packet;
}

ospf::SignResult sign_packet(ospf::AuthEngine& engine, std::vector<std::uint8_t> packet,
                             std::optional<std::uint8_t> key_id, std::uint32_t sequence,
                             TimePoint now,
                             std::optional<std::uint32_t> source_address = std::nullopt)
{
    ospf::SignOptions options;
    options.key_id = key_id;
    options.sequence = sequence;
    options.now = now;
    options.source_address = source_address;
    return engine.sign(std::move(packet), options);
}

ospf::AuthResult verify_packet(ospf::AuthEngine& engine,
                               const std::vector<std::uint8_t>& packet, TimePoint now,
                               std::optional<std::uint32_t> source_address = std::nullopt)
{
    return engine.verify(packet.data(), packet.size(), source_address, now);
}

void test_sha256()
{
    CHECK(digest_matches(ospf::Sha256::digest(nullptr, 0),
                         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

    const std::vector<std::uint8_t> abc = {'a', 'b', 'c'};
    CHECK(digest_matches(ospf::Sha256::digest(abc.data(), abc.size()),
                         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const std::vector<std::uint8_t> long_bytes(long_message.begin(), long_message.end());
    CHECK(digest_matches(ospf::Sha256::digest(long_bytes.data(), long_bytes.size()),
                         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    ospf::Sha256 streaming;
    streaming.update(abc.data(), 1);
    streaming.update(abc.data() + 1, 2);
    CHECK(digest_matches(streaming.finalize(),
                         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    std::vector<std::uint8_t> block_boundary(64, 0x61);
    CHECK(digest_matches(ospf::Sha256::digest(block_boundary.data(), block_boundary.size()),
                         "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
}

void test_hmac_sha256()
{
    std::vector<std::uint8_t> key_20(20, 0x0b);
    const std::vector<std::uint8_t> hi_there = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
    CHECK(digest_matches(ospf::hmac_sha256(key_20, hi_there),
                         "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const std::vector<std::uint8_t> jefe = {'J', 'e', 'f', 'e'};
    const std::string nothing_text = "what do ya want for nothing?";
    const std::vector<std::uint8_t> nothing(nothing_text.begin(), nothing_text.end());
    CHECK(digest_matches(ospf::hmac_sha256(jefe, nothing),
                         "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));

    std::vector<std::uint8_t> key_131(131, 0xaa);
    const std::string large_text =
        "Test Using Larger Than Block-Size Key - Hash Key First";
    const std::vector<std::uint8_t> large_data(large_text.begin(), large_text.end());
    CHECK(digest_matches(ospf::hmac_sha256(key_131, large_data),
                         "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));

    const std::string long_text =
        "This is a test using a larger than block-size key and a larger than block-size data. "
        "The key needs to be hashed before being used by the HMAC algorithm.";
    const std::vector<std::uint8_t> long_data(long_text.begin(), long_text.end());
    CHECK(digest_matches(ospf::hmac_sha256(key_131, long_data),
                         "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));
}

void test_packet_parsing()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(7, "parsing-secret"));

    auto signed_hello = sign_packet(engine, make_hello(0x01010101u, 0x00000001u, false),
                                    static_cast<std::uint8_t>(7), 1234, at(10));
    CHECK(signed_hello.error == ospf::AuthError::Ok);

    ospf::PacketLayout layout;
    CHECK(ospf::parse_packet(signed_hello.packet.data(), signed_hello.packet.size(),
                             layout) == ospf::AuthError::Ok);
    CHECK(layout.header.version == 2);
    CHECK(layout.header.type == ospf::PacketType::Hello);
    CHECK(layout.header.packet_length == 34);
    CHECK(layout.header.router_id == 0x01010101u);
    CHECK(layout.header.area_id == 1u);
    CHECK(layout.header.auth_type == 2);
    CHECK(layout.header.key_id == 7);
    CHECK(layout.header.auth_data_length == 32);
    CHECK(layout.header.sequence == 1234u);
    CHECK(!layout.has_lls);
    CHECK(layout.lls_bytes == 0);
    CHECK(layout.digest_offset == 34);
    CHECK(layout.total_bytes == 66);

    auto signed_lls = sign_packet(engine, make_hello(0x02020202u, 1u, true),
                                  static_cast<std::uint8_t>(7), 5, at(10));
    CHECK(signed_lls.error == ospf::AuthError::Ok);

    ospf::PacketLayout lls_layout;
    CHECK(ospf::parse_packet(signed_lls.packet.data(), signed_lls.packet.size(),
                             lls_layout) == ospf::AuthError::Ok);
    CHECK(lls_layout.has_lls);
    CHECK(lls_layout.lls_offset == 34);
    CHECK(lls_layout.lls_bytes == 16);
    CHECK(lls_layout.digest_offset == 50);
    CHECK(lls_layout.total_bytes == 82);
}

void test_ospf_digest_known_answers()
{
    std::vector<std::uint8_t> key(32);
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(i);
    }

    ospf::AuthEngine engine;
    CHECK(engine.keys().add(0x11, key, at(0), at(1000)));

    auto plain = sign_packet(engine, make_hello(0x01020304u, 5u, false),
                             static_cast<std::uint8_t>(0x11), 7, at(5));
    CHECK(plain.error == ospf::AuthError::Ok);
    CHECK(trailer_matches(plain.packet,
                          "04e484996de92cb6281a982ed0774c6879a33a9bc0312532ac600b2e5dbcc043"));

    auto with_lls = sign_packet(engine, make_hello(0x01020304u, 5u, true),
                                static_cast<std::uint8_t>(0x11), 7, at(5));
    CHECK(with_lls.error == ospf::AuthError::Ok);
    CHECK(trailer_matches(with_lls.packet,
                          "86242e0d8580182cca0c19260d8607e4df78d178f0fc5e7828bdca2cf3ec1de7"));

    auto source_bound = sign_packet(engine, make_hello(0x01020304u, 5u, false),
                                    static_cast<std::uint8_t>(0x11), 7, at(5),
                                    0x0a000001u);
    CHECK(source_bound.error == ospf::AuthError::Ok);
    CHECK(trailer_matches(source_bound.packet,
                          "5d7c99bf9dc6c5217359ba2a9b9586008f6328074bed3a57b4f90aaffd47f63c"));
}

void test_basic_verification_and_replay()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(11, "replay-secret"));

    auto first = sign_packet(engine, make_hello(1u, 1u, false),
                             static_cast<std::uint8_t>(11), 10, at(5));
    auto second = sign_packet(engine, make_hello(1u, 1u, false),
                              static_cast<std::uint8_t>(11), 11, at(5));
    auto old = sign_packet(engine, make_hello(1u, 1u, false),
                           static_cast<std::uint8_t>(11), 9, at(5));
    CHECK(first.error == ospf::AuthError::Ok);
    CHECK(second.error == ospf::AuthError::Ok);
    CHECK(old.error == ospf::AuthError::Ok);

    auto result = verify_packet(engine, first.packet, at(5));
    CHECK(result.accepted);
    CHECK(result.matched_key_id == 11);

    result = verify_packet(engine, second.packet, at(5));
    CHECK(result.accepted);

    result = verify_packet(engine, old.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::SequenceRegression);

    result = verify_packet(engine, first.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::SequenceRegression);

    auto seq_twelve = sign_packet(engine, make_hello(1u, 1u, false),
                                  static_cast<std::uint8_t>(11), 12, at(5));
    auto tampered = seq_twelve.packet;
    tampered[27] ^= 0x01u;
    result = verify_packet(engine, tampered, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    result = verify_packet(engine, seq_twelve.packet, at(5));
    CHECK(result.accepted);
}

void test_tamper_and_downgrade()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(3, "downgrade-secret"));

    auto signed_packet = sign_packet(engine, make_lsu(9u, 2u),
                                     static_cast<std::uint8_t>(3), 1, at(5));
    CHECK(signed_packet.error == ospf::AuthError::Ok);

    auto tampered = signed_packet.packet;
    tampered[24] ^= 0x80u;
    auto result = verify_packet(engine, tampered, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    auto digest_flipped = signed_packet.packet;
    digest_flipped.back() ^= 0xffu;
    result = verify_packet(engine, digest_flipped, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    auto downgrade_null = signed_packet.packet;
    write_be16(downgrade_null, 14, 0);
    result = verify_packet(engine, downgrade_null, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::AuthTypeNotCryptographic);

    auto downgrade_password = signed_packet.packet;
    write_be16(downgrade_password, 14, 1);
    result = verify_packet(engine, downgrade_password, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::AuthTypeNotCryptographic);

    auto wrong_version = signed_packet.packet;
    wrong_version[0] = 3;
    result = verify_packet(engine, wrong_version, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::BadVersion);

    auto wrong_type = signed_packet.packet;
    wrong_type[1] = 99;
    result = verify_packet(engine, wrong_type, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::BadPacketType);
}

void test_auth_length_and_lls_attacks()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(21, "length-secret"));

    auto valid_lls = sign_packet(engine, make_hello(5u, 3u, true),
                                 static_cast<std::uint8_t>(21), 1, at(5));
    CHECK(valid_lls.error == ospf::AuthError::Ok);

    for (std::uint8_t bad_length : {0u, 31u, 33u, 255u}) {
        auto attacked = valid_lls.packet;
        attacked[19] = bad_length;
        auto result = verify_packet(engine, attacked, at(5));
        CHECK(!result.accepted);
        CHECK_ERROR(result, ospf::AuthError::AuthDataLengthInvalid);
    }

    auto short_trailer = valid_lls.packet;
    short_trailer.pop_back();
    auto result = verify_packet(engine, short_trailer, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsBoundaryMismatch);

    auto lls_too_short = valid_lls.packet;
    write_be16(lls_too_short, 34, 3);
    result = verify_packet(engine, lls_too_short, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsBoundaryMismatch);

    auto lls_too_long = valid_lls.packet;
    write_be16(lls_too_long, 34, 5);
    result = verify_packet(engine, lls_too_long, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsBoundaryMismatch);

    auto lls_truncated = valid_lls.packet;
    lls_truncated.erase(lls_truncated.end() - 8, lls_truncated.end());
    result = verify_packet(engine, lls_truncated, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsBoundaryMismatch);

    auto lls_bit_cleared = valid_lls.packet;
    lls_bit_cleared[33] &= static_cast<std::uint8_t>(~ospf::kLlsOptionBit);
    result = verify_packet(engine, lls_bit_cleared, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsBoundaryMismatch);

    auto lls_value_tampered = valid_lls.packet;
    lls_value_tampered[43] ^= 0x01u;
    result = verify_packet(engine, lls_value_tampered, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    ospf::AuthEngine lax_engine;
    lax_engine.keys().add(21, "length-secret");
    ospf::AuthConfig lax_config;
    lax_config.validate_lls_tlvs = false;
    lax_engine.set_config(lax_config);

    auto malformed_lls = sign_packet(lax_engine, make_hello(6u, 3u, true, true),
                                     static_cast<std::uint8_t>(21), 1, at(5));
    CHECK(malformed_lls.error == ospf::AuthError::Ok);

    ospf::AuthEngine strict_engine;
    strict_engine.keys().add(21, "length-secret");
    result = verify_packet(strict_engine, malformed_lls.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::LlsMalformed);

    result = verify_packet(lax_engine, malformed_lls.packet, at(5));
    CHECK(result.accepted);
}

void test_key_lifetime_and_rollover()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(1, "old-key", at(0), at(100)));
    CHECK(engine.keys().add(2, "new-key", at(50), at(200)));
    CHECK(!engine.keys().add(0, std::string()));

    auto old_packet = sign_packet(engine, make_dbd(7u, 1u, false),
                                  static_cast<std::uint8_t>(1), 1, at(60));
    auto new_packet = sign_packet(engine, make_dbd(8u, 1u, false),
                                  static_cast<std::uint8_t>(2), 1, at(60));
    CHECK(old_packet.error == ospf::AuthError::Ok);
    CHECK(new_packet.error == ospf::AuthError::Ok);

    auto result = verify_packet(engine, old_packet.packet, at(60));
    CHECK(result.accepted);
    CHECK(result.matched_key_id == 1);

    result = verify_packet(engine, new_packet.packet, at(60));
    CHECK(result.accepted);
    CHECK(result.matched_key_id == 2);

    auto auto_selected = sign_packet(engine, make_dbd(10u, 1u, false),
                                     std::nullopt, 1, at(60));
    CHECK(auto_selected.error == ospf::AuthError::Ok);
    CHECK(auto_selected.key_id == 2);
    result = verify_packet(engine, auto_selected.packet, at(60));
    CHECK(result.accepted);

    auto late_old = sign_packet(engine, make_dbd(11u, 1u, false),
                                static_cast<std::uint8_t>(1), 1, at(80));
    CHECK(late_old.error == ospf::AuthError::Ok);
    result = verify_packet(engine, late_old.packet, at(120));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::KeyExpired);

    auto late_new = sign_packet(engine, make_dbd(12u, 1u, false),
                                static_cast<std::uint8_t>(2), 1, at(80));
    CHECK(late_new.error == ospf::AuthError::Ok);
    result = verify_packet(engine, late_new.packet, at(120));
    CHECK(result.accepted);

    auto future_new = sign_packet(engine, make_dbd(13u, 1u, false),
                                   static_cast<std::uint8_t>(2), 1, at(60));
    CHECK(future_new.error == ospf::AuthError::Ok);
    result = verify_packet(engine, future_new.packet, at(40));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::KeyNotYetValid);

    auto at_boundary = sign_packet(engine, make_dbd(14u, 1u, false),
                                   static_cast<std::uint8_t>(1), 1, at(99));
    CHECK(at_boundary.error == ospf::AuthError::Ok);
    result = verify_packet(engine, at_boundary.packet, at(100));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::KeyExpired);

    auto missing = sign_packet(engine, make_dbd(15u, 1u, false),
                               static_cast<std::uint8_t>(99), 1, at(60));
    CHECK(missing.error == ospf::AuthError::UnknownKeyId);

    ospf::AuthEngine no_keys;
    auto no_key = sign_packet(no_keys, make_dbd(13u, 1u, false),
                              std::nullopt, 1, at(60));
    CHECK(no_key.error == ospf::AuthError::NoUsableKey);
}

void test_sequence_scoping_and_restart_window()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(31, "sequence-secret"));

    auto hello_a = sign_packet(engine, make_hello(100u, 1u, false),
                               static_cast<std::uint8_t>(31), 10, at(5));
    auto hello_b = sign_packet(engine, make_hello(200u, 1u, false),
                               static_cast<std::uint8_t>(31), 2, at(5));
    auto dbd_a = sign_packet(engine, make_dbd(100u, 1u, false),
                             static_cast<std::uint8_t>(31), 10, at(5));
    CHECK(hello_a.error == ospf::AuthError::Ok);
    CHECK(hello_b.error == ospf::AuthError::Ok);
    CHECK(dbd_a.error == ospf::AuthError::Ok);

    auto result = verify_packet(engine, hello_a.packet, at(5));
    CHECK(result.accepted);
    result = verify_packet(engine, hello_b.packet, at(5));
    CHECK(result.accepted);
    result = verify_packet(engine, dbd_a.packet, at(5));
    CHECK(result.accepted);
    CHECK(engine.replay_state_count() == 3);

    auto hello_a_old = sign_packet(engine, make_hello(100u, 1u, false),
                                   static_cast<std::uint8_t>(31), 9, at(5));
    result = verify_packet(engine, hello_a_old.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::SequenceRegression);

    auto dbd_a_old = sign_packet(engine, make_dbd(100u, 1u, false),
                                 static_cast<std::uint8_t>(31), 9, at(5));
    result = verify_packet(engine, dbd_a_old.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::SequenceRegression);

    const std::uint32_t boot_one = 1u << 16u;
    auto restart = sign_packet(engine, make_hello(100u, 1u, false),
                               static_cast<std::uint8_t>(31), boot_one, at(5));
    CHECK(restart.error == ospf::AuthError::Ok);
    result = verify_packet(engine, restart.packet, at(5));
    CHECK(result.accepted);

    auto restart_next = sign_packet(engine, make_hello(100u, 1u, false),
                                    static_cast<std::uint8_t>(31), boot_one + 1, at(5));
    result = verify_packet(engine, restart_next.packet, at(5));
    CHECK(result.accepted);

    auto beyond_window = sign_packet(engine, make_hello(100u, 1u, false),
                                     static_cast<std::uint8_t>(31), (3u << 16u), at(5));
    result = verify_packet(engine, beyond_window.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::RestartWindowExceeded);

    auto after_rejection = sign_packet(engine, make_hello(100u, 1u, false),
                                       static_cast<std::uint8_t>(31), boot_one + 2, at(5));
    result = verify_packet(engine, after_rejection.packet, at(5));
    CHECK(result.accepted);

    auto stale_boot = sign_packet(engine, make_hello(100u, 1u, false),
                                  static_cast<std::uint8_t>(31), 20, at(5));
    result = verify_packet(engine, stale_boot.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::SequenceRegression);

    ospf::AuthEngine wide_engine;
    wide_engine.keys().add(31, "sequence-secret");
    ospf::AuthConfig wide_config;
    wide_config.restart_window = 2;
    wide_engine.set_config(wide_config);
    auto initial = sign_packet(wide_engine, make_hello(300u, 1u, false),
                               static_cast<std::uint8_t>(31), 10, at(5));
    result = verify_packet(wide_engine, initial.packet, at(5));
    CHECK(result.accepted);
    auto two_boots = sign_packet(wide_engine, make_hello(300u, 1u, false),
                                 static_cast<std::uint8_t>(31), (2u << 16u), at(5));
    result = verify_packet(wide_engine, two_boots.packet, at(5));
    CHECK(result.accepted);

    auto area_change = sign_packet(engine, make_hello(100u, 2u, false),
                                   static_cast<std::uint8_t>(31), 1, at(5));
    result = verify_packet(engine, area_change.packet, at(5));
    CHECK(result.accepted);
    CHECK(engine.replay_state_count() == 4);

    engine.forget_neighbor(1u, 100u);
    CHECK(engine.replay_state_count() == 2);
}

void test_apad_and_source_address_binding()
{
    const auto constant_apad = ospf::make_apad();
    CHECK(constant_apad[0] == 0x87u);
    CHECK(constant_apad[1] == 0x8fu);
    CHECK(constant_apad[2] == 0xe1u);
    CHECK(constant_apad[3] == 0xf3u);
    CHECK(constant_apad[28] == 0x87u);
    CHECK(constant_apad[31] == 0xf3u);

    const auto bound_apad = ospf::make_apad(0x0a000001u);
    CHECK(bound_apad[0] == 0x0au);
    CHECK(bound_apad[1] == 0x00u);
    CHECK(bound_apad[2] == 0x00u);
    CHECK(bound_apad[3] == 0x01u);
    CHECK(bound_apad[4] == 0x87u);
    CHECK(bound_apad[7] == 0xf3u);

    ospf::AuthEngine engine;
    CHECK(engine.keys().add(41, "apad-secret"));

    auto bound_packet = sign_packet(engine, make_hello(400u, 1u, false),
                                    static_cast<std::uint8_t>(41), 1, at(5),
                                    0x0a000001u);
    CHECK(bound_packet.error == ospf::AuthError::Ok);

    auto result = verify_packet(engine, bound_packet.packet, at(5), 0x0a000001u);
    CHECK(result.accepted);

    result = verify_packet(engine, bound_packet.packet, at(5));
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    result = verify_packet(engine, bound_packet.packet, at(5), 0x0a000002u);
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    auto constant_packet = sign_packet(engine, make_hello(401u, 1u, false),
                                       static_cast<std::uint8_t>(41), 1, at(5));
    result = verify_packet(engine, constant_packet.packet, at(5), 0x0a000001u);
    CHECK(!result.accepted);
    CHECK_ERROR(result, ospf::AuthError::DigestMismatch);

    result = verify_packet(engine, constant_packet.packet, at(5));
    CHECK(result.accepted);
}

void test_multiple_messages_and_types()
{
    ospf::AuthEngine engine;
    CHECK(engine.keys().add(51, "multi-secret"));

    std::vector<ospf::SignResult> messages;
    for (std::uint32_t sequence = 1; sequence <= 5; ++sequence) {
        messages.push_back(sign_packet(engine, make_lsu(500u, 1u),
                                       static_cast<std::uint8_t>(51), sequence, at(5)));
        CHECK(messages.back().error == ospf::AuthError::Ok);
    }

    for (const auto& message : messages) {
        auto result = verify_packet(engine, message.packet, at(5));
        CHECK(result.accepted);
    }

    auto replay = verify_packet(engine, messages[2].packet, at(5));
    CHECK(!replay.accepted);
    CHECK_ERROR(replay, ospf::AuthError::SequenceRegression);

    auto hello = sign_packet(engine, make_hello(500u, 1u, true),
                             static_cast<std::uint8_t>(51), 1, at(5));
    CHECK(hello.error == ospf::AuthError::Ok);
    auto result = verify_packet(engine, hello.packet, at(5));
    CHECK(result.accepted);
}

} // namespace

int main()
{
    test_sha256();
    test_hmac_sha256();
    test_packet_parsing();
    test_ospf_digest_known_answers();
    test_basic_verification_and_replay();
    test_tamper_and_downgrade();
    test_auth_length_and_lls_attacks();
    test_key_lifetime_and_rollover();
    test_sequence_scoping_and_restart_window();
    test_apad_and_source_address_binding();
    test_multiple_messages_and_types();

    if (g_failures == 0) {
        std::cout << "All " << g_checks << " checks passed\n";
        return 0;
    }

    std::cerr << g_failures << " of " << g_checks << " checks failed\n";
    return 1;
}
