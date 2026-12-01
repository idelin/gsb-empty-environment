#include "ospfv3_security.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using ospfv3::kAuthenticationTrailerFixedLength;
using ospfv3::kAuthenticationTrailerLengthSha256;
using ospfv3::kLsaHeaderLength;
using ospfv3::kOspfv3HeaderLength;

class TestFailure : public std::exception {
public:
    explicit TestFailure(const std::string& message) : message_(message) {}

    const char* what() const noexcept override {
        return message_.c_str();
    }

private:
    std::string message_;
};

void require(bool condition, const char* expression, int line) {
    if (!condition) {
        throw TestFailure(
            "line " + std::to_string(line) + ": " + expression);
    }
}

#define REQUIRE(expression) require((expression), #expression, __LINE__)

std::uint8_t hex_nibble(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    throw TestFailure("invalid hexadecimal digit");
}

ospfv3::Digest256 digest_from_hex(const char* text) {
    ospfv3::Digest256 digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<std::uint8_t>(
            (hex_nibble(text[i * 2U]) << 4U) |
            hex_nibble(text[i * 2U + 1U]));
    }
    return digest;
}

void put_u16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>(value & 0xffU);
}

void put_u24(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 2U] = static_cast<std::uint8_t>(value & 0xffU);
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 3U] = static_cast<std::uint8_t>(value & 0xffU);
}

void put_u64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8U; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(
            (value >> (56U - i * 8U)) & 0xffU);
    }
}

std::array<std::uint8_t, 16> source_address() {
    return {
        0x20U, 0x01U, 0x0dU, 0xb8U,
        0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x01U,
    };
}

Bytes make_lsa(
    std::uint16_t lsa_type,
    std::uint32_t advertising_router,
    std::uint16_t age,
    std::uint32_t sequence,
    const Bytes& payload) {
    Bytes lsa(kLsaHeaderLength + payload.size(), 0U);
    put_u16(lsa, 0U, age);
    put_u16(lsa, 2U, lsa_type);
    put_u32(lsa, 4U, 1U);
    put_u32(lsa, 8U, advertising_router);
    put_u32(lsa, 12U, sequence);
    put_u16(
        lsa,
        18U,
        static_cast<std::uint16_t>(lsa.size()));
    std::copy(payload.begin(), payload.end(), lsa.begin() + 20);
    put_u16(
        lsa,
        16U,
        ospfv3::compute_lsa_checksum(lsa.data(), lsa.size()));
    return lsa;
}

Bytes make_router_lsa_payload(std::uint16_t link_count) {
    Bytes payload(4U + static_cast<std::size_t>(link_count) * 16U, 0U);
    put_u16(payload, 2U, link_count);
    return payload;
}

Bytes make_lsu_packet(
    std::uint32_t sender,
    std::uint8_t instance,
    const std::vector<Bytes>& lsas) {
    Bytes packet(kOspfv3HeaderLength + 4U, 0U);
    packet[0] = 3U;
    packet[1] = 4U;
    put_u32(packet, 4U, sender);
    put_u32(packet, 8U, 0x00000001U);
    packet[14] = instance;
    put_u32(packet, 16U, static_cast<std::uint32_t>(lsas.size()));

    for (const Bytes& lsa : lsas) {
        packet.insert(packet.end(), lsa.begin(), lsa.end());
    }

    put_u16(
        packet,
        2U,
        static_cast<std::uint16_t>(packet.size()));
    return packet;
}

Bytes make_hello_packet(
    std::uint32_t sender,
    std::uint8_t instance,
    std::uint32_t options) {
    Bytes packet(36U, 0U);
    packet[0] = 3U;
    packet[1] = 1U;
    put_u16(packet, 2U, static_cast<std::uint16_t>(packet.size()));
    put_u32(packet, 4U, sender);
    put_u32(packet, 8U, 0x00000001U);
    packet[14] = instance;

    put_u32(packet, 16U, 1U);
    packet[20] = 1U;
    put_u24(packet, 21U, options);
    put_u16(packet, 24U, 10U);
    put_u16(packet, 26U, 40U);
    return packet;
}

void write_auth_trailer(
    Bytes& packet,
    std::size_t trailer_offset,
    std::uint32_t sa_id,
    std::uint64_t sequence) {
    put_u16(packet, trailer_offset, 1U);
    put_u16(packet, trailer_offset + 2U, 48U);
    put_u32(packet, trailer_offset + 4U, sa_id);
    put_u64(packet, trailer_offset + 8U, sequence);
}

void refresh_digest(
    Bytes& packet,
    std::size_t trailer_offset,
    const std::vector<std::uint8_t>& key) {
    ospfv3::Digest256 digest{};
    const ospfv3::Status status = ospfv3::compute_authentication_digest(
        packet.data(),
        packet.size(),
        trailer_offset,
        source_address(),
        key,
        digest);
    if (!status.ok()) {
        throw TestFailure("failed to compute authentication digest");
    }
    std::copy(
        digest.begin(),
        digest.end(),
        packet.begin() +
            static_cast<std::ptrdiff_t>(
                trailer_offset + ospfv3::kAuthenticationTrailerFixedLength));
}

Bytes seal_packet(
    Bytes packet,
    std::uint32_t sa_id,
    std::uint64_t sequence,
    const std::vector<std::uint8_t>& key) {
    const std::size_t trailer_offset = packet.size();
    packet.resize(trailer_offset + ospfv3::kAuthenticationTrailerLengthSha256, 0U);
    write_auth_trailer(packet, trailer_offset, sa_id, sequence);
    refresh_digest(packet, trailer_offset, key);
    return packet;
}

ospfv3::VerificationPolicy make_policy(
    std::uint32_t sender,
    const std::vector<std::uint8_t>& key,
    std::uint32_t sa_id = 7U) {
    ospfv3::VerificationPolicy policy;
    policy.local_router_id = 0x01020304U;
    policy.require_known_adjacency = true;
    policy.adjacent_router_ids.insert(sender);
    policy.security_associations[sa_id].key = key;
    return policy;
}

bool independent_fletcher_check(const Bytes& lsa) {
    std::uint32_t c0 = 0U;
    std::uint32_t c1 = 0U;
    for (std::size_t i = 0; i < lsa.size(); ++i) {
        const std::uint32_t octet = i < 2U
            ? 0U
            : static_cast<std::uint32_t>(lsa[i]);
        c0 = (c0 + octet) % 255U;
        c1 = (c1 + c0) % 255U;
    }
    return c0 == 0U && c1 == 0U;
}

void test_sha256_vectors() {
    const ospfv3::Digest256 empty =
        ospfv3::Sha256::digest(nullptr, 0U);
    const ospfv3::Digest256 expected_empty = digest_from_hex(
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855");
    REQUIRE(empty == expected_empty);

    const char* abc = "abc";
    const ospfv3::Digest256 abc_digest = ospfv3::Sha256::digest(
        reinterpret_cast<const std::uint8_t*>(abc),
        3U);
    const ospfv3::Digest256 expected_abc = digest_from_hex(
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad");
    REQUIRE(abc_digest == expected_abc);

    const char* two_block =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const ospfv3::Digest256 two_block_digest = ospfv3::Sha256::digest(
        reinterpret_cast<const std::uint8_t*>(two_block),
        56U);
    const ospfv3::Digest256 expected_two_block = digest_from_hex(
        "248d6a61d20638b8e5c026930c3e6039"
        "a33ce45964ff2167f6ecedd419db06c1");
    REQUIRE(two_block_digest == expected_two_block);
}

void test_hmac_vectors() {
    std::vector<std::uint8_t> key(20U, 0x0bU);
    const char* message = "Hi There";
    const auto message_bytes =
        reinterpret_cast<const std::uint8_t*>(message);
    const ospfv3::Digest256 digest = ospfv3::HmacSha256::compute(
        key.data(),
        key.size(),
        message_bytes,
        8U);
    const ospfv3::Digest256 expected = digest_from_hex(
        "b0344c61d8db38535ca8afceaf0bf12b"
        "881dc200c9833da726e9376c2e32cff7");
    REQUIRE(digest == expected);

    std::vector<std::uint8_t> long_key(131U, 0xaaU);
    const char* long_message =
        "Test Using Larger Than Block-Size Key - Hash Key First";
    const ospfv3::Digest256 long_digest = ospfv3::HmacSha256::compute(
        long_key.data(),
        long_key.size(),
        reinterpret_cast<const std::uint8_t*>(long_message),
        54U);
    const ospfv3::Digest256 expected_long = digest_from_hex(
        "60e431591ee0b67f0d8a26aacbf5b77f"
        "8e0bc6213728c5140546040f0ee37f54");
    REQUIRE(long_digest == expected_long);
}

void test_valid_packet_and_fletcher() {
    const std::vector<std::uint8_t> key = {0x01U, 0x23U, 0x45U, 0x67U};
    const std::uint32_t sender = 0x0a0b0c0dU;
    Bytes lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x11121314U,
        10U,
        0x80000001U,
        make_router_lsa_payload(0U));
    REQUIRE(independent_fletcher_check(lsa));
    REQUIRE(ospfv3::verify_lsa_checksum(lsa.data(), lsa.size()));

    Bytes packet = make_lsu_packet(sender, 7U, {lsa});
    packet = seal_packet(packet, 7U, 1U, key);

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(packet.data(), packet.size(), source_address());
    REQUIRE(result.accepted);
    REQUIRE(result.status.ok());
    REQUIRE(result.packet.lsas.size() == 1U);
    REQUIRE(result.packet.lsas[0].recognized_type);
    REQUIRE(result.packet.lsas[0].element_count == 0U);
}

void test_rfc7166_digest_construction() {
    const std::vector<std::uint8_t> key = {0xdeU, 0xadU, 0xbeU, 0xefU};
    const std::uint32_t sender = 0x0a0b0c0dU;
    const ospfv3::Ipv6Address source = source_address();
    Bytes packet = make_lsu_packet(
        sender,
        7U,
        {make_lsa(
            static_cast<std::uint16_t>(ospfv3::LsaType::Router),
            0x12121212U,
            10U,
            0x8000000bU,
            make_router_lsa_payload(0U))});

    put_u16(packet, 12U, 0x1234U);
    const std::size_t trailer_offset = packet.size();
    packet.resize(
        trailer_offset + ospfv3::kAuthenticationTrailerLengthSha256,
        0U);
    write_auth_trailer(packet, trailer_offset, 7U, 13U);

    ospfv3::Digest256 computed{};
    const ospfv3::Status status = ospfv3::compute_authentication_digest(
        packet.data(),
        packet.size(),
        trailer_offset,
        source,
        key,
        computed);
    REQUIRE(status.ok());

    Bytes independent_input = packet;
    independent_input[12U] = 0U;
    independent_input[13U] = 0U;
    std::copy(source.begin(), source.end(),
        independent_input.begin() +
            static_cast<std::ptrdiff_t>(
                trailer_offset + kAuthenticationTrailerFixedLength));
    for (std::size_t i = 16U; i < 32U; i += 4U) {
        independent_input[
            trailer_offset + kAuthenticationTrailerFixedLength + i] = 0x87U;
        independent_input[
            trailer_offset + kAuthenticationTrailerFixedLength + i + 1U] =
            0x8fU;
        independent_input[
            trailer_offset + kAuthenticationTrailerFixedLength + i + 2U] =
            0xe1U;
        independent_input[
            trailer_offset + kAuthenticationTrailerFixedLength + i + 3U] =
            0xf3U;
    }

    const ospfv3::Digest256 expected = ospfv3::HmacSha256::compute(
        key.data(),
        key.size(),
        independent_input.data(),
        independent_input.size());
    REQUIRE(computed == expected);

    std::copy(
        expected.begin(),
        expected.end(),
        packet.begin() +
            static_cast<std::ptrdiff_t>(
                trailer_offset + kAuthenticationTrailerFixedLength));
    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(packet.data(), packet.size(), source);
    REQUIRE(result.accepted);
}

void test_supported_lsa_payloads() {
    const std::vector<std::uint8_t> key = {0x11U, 0x22U, 0x33U, 0x44U};
    const std::uint32_t sender = 0x0a0b0c0dU;

    Bytes network_payload(8U, 0U);
    put_u32(network_payload, 0U, 1U);
    put_u32(network_payload, 4U, sender);
    const Bytes network_lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Network),
        sender,
        20U,
        0x80000002U,
        network_payload);

    Bytes prefix_payload(20U, 0U);
    put_u16(prefix_payload, 0U, 1U);
    put_u16(prefix_payload, 2U, 0x2001U);
    put_u32(prefix_payload, 4U, 0U);
    put_u32(prefix_payload, 8U, sender);
    prefix_payload[12U] = 32U;
    prefix_payload[13U] = 0U;
    put_u16(prefix_payload, 14U, 10U);
    put_u32(prefix_payload, 16U, 0x20010db8U);
    const Bytes prefix_lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::IntraAreaPrefix),
        sender,
        30U,
        0x80000003U,
        prefix_payload);

    Bytes packet = make_lsu_packet(sender, 7U, {network_lsa, prefix_lsa});
    packet = seal_packet(packet, 7U, 2U, key);

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(packet.data(), packet.size(), source_address());
    REQUIRE(result.accepted);
    REQUIRE(result.packet.lsas.size() == 2U);
    REQUIRE(result.packet.lsas[0].recognized_type);
    REQUIRE(result.packet.lsas[0].element_count == 1U);
    REQUIRE(result.packet.lsas[1].recognized_type);
    REQUIRE(result.packet.lsas[1].element_count == 1U);
}

void test_missing_authentication_trailer() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    Bytes packet = make_lsu_packet(sender, 7U, {});
    ospfv3::ParsedOspfv3Packet parsed;
    const ospfv3::Status status =
        ospfv3::parse_packet(packet.data(), packet.size(), parsed);
    REQUIRE(!status.ok());
    REQUIRE(status.code == ospfv3::ErrorCode::MissingAuthenticationTrailer);
}

void test_authentication_bit_mismatch() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x01U, 0x02U, 0x03U, 0x04U};
    Bytes packet = make_hello_packet(sender, 7U, 0U);
    packet = seal_packet(packet, 7U, 3U, key);

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(packet.data(), packet.size(), source_address());
    REQUIRE(!result.accepted);
    REQUIRE(result.status.code ==
            ospfv3::ErrorCode::AuthenticationBitMismatch);
}

void test_lls_bit_mismatch_and_valid_lls() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x10U, 0x20U, 0x30U, 0x40U};
    const std::uint32_t options =
        ospfv3::kOspfv3OptionAuthenticationTrailer |
        ospfv3::kOspfv3OptionLls;

    Bytes broken = make_hello_packet(sender, 7U, options);
    broken = seal_packet(broken, 7U, 4U, key);
    ospfv3::ParsedOspfv3Packet parsed;
    const ospfv3::Status broken_status =
        ospfv3::parse_packet(broken.data(), broken.size(), parsed);
    REQUIRE(!broken_status.ok());
    REQUIRE(broken_status.code == ospfv3::ErrorCode::LlsBitMismatch);

    Bytes valid = make_hello_packet(sender, 7U, options);
    Bytes lls(4U, 0U);
    put_u16(lls, 0U, 1U);
    valid.insert(valid.end(), lls.begin(), lls.end());
    valid = seal_packet(valid, 7U, 5U, key);

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(valid.data(), valid.size(), source_address());
    REQUIRE(result.accepted);
    REQUIRE(result.packet.lls_present);
    REQUIRE(result.packet.lls_length == 4U);
}

void test_length_and_authentication_tampering() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x90U, 0x91U, 0x92U};
    Bytes packet = make_lsu_packet(
        sender,
        7U,
        {make_lsa(
            static_cast<std::uint16_t>(ospfv3::LsaType::Router),
            0x55555555U,
            10U,
            0x80000004U,
            make_router_lsa_payload(0U))});
    packet = seal_packet(packet, 7U, 6U, key);

    Bytes extended = packet;
    extended.push_back(0U);
    ospfv3::ParsedOspfv3Packet parsed;
    const ospfv3::Status extra_status =
        ospfv3::parse_packet(extended.data(), extended.size(), parsed);
    REQUIRE(!extra_status.ok());
    REQUIRE(extra_status.code ==
            ospfv3::ErrorCode::AuthenticationLengthMismatch);

    Bytes tampered = packet;
    const std::size_t trailer_offset =
        tampered.size() - ospfv3::kAuthenticationTrailerLengthSha256;
    tampered[trailer_offset + 16U] ^= 0x01U;

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(tampered.data(), tampered.size(), source_address());
    REQUIRE(!result.accepted);
    REQUIRE(result.status.code == ospfv3::ErrorCode::AuthenticationFailed);
}

void test_sequence_replay_and_isolation() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x51U, 0x52U, 0x53U};
    const Bytes lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x22222222U,
        5U,
        0x80000005U,
        make_router_lsa_payload(0U));

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));

    Bytes first = make_lsu_packet(sender, 7U, {lsa});
    first = seal_packet(first, 7U, 100U, key);
    REQUIRE(verifier.verify(
                first.data(), first.size(), source_address()).accepted);

    const ospfv3::VerificationResult replay =
        verifier.verify(first.data(), first.size(), source_address());
    REQUIRE(!replay.accepted);
    REQUIRE(replay.status.code == ospfv3::ErrorCode::ReplayDetected);

    Bytes lower = make_lsu_packet(sender, 7U, {lsa});
    lower = seal_packet(lower, 7U, 99U, key);
    const ospfv3::VerificationResult rollback =
        verifier.verify(lower.data(), lower.size(), source_address());
    REQUIRE(!rollback.accepted);
    REQUIRE(rollback.status.code == ospfv3::ErrorCode::ReplayDetected);

    Bytes higher = make_lsu_packet(sender, 7U, {lsa});
    higher = seal_packet(higher, 7U, 101U, key);
    REQUIRE(verifier.verify(
                higher.data(), higher.size(), source_address()).accepted);

    Bytes other_type = make_hello_packet(
        sender,
        7U,
        ospfv3::kOspfv3OptionAuthenticationTrailer);
    other_type = seal_packet(other_type, 7U, 100U, key);
    REQUIRE(verifier.verify(
                other_type.data(),
                other_type.size(),
                source_address())
                .accepted);

    const ospfv3::VerificationResult hello_replay =
        verifier.verify(
            other_type.data(), other_type.size(), source_address());
    REQUIRE(!hello_replay.accepted);
    REQUIRE(hello_replay.status.code == ospfv3::ErrorCode::ReplayDetected);

    Bytes other_instance = make_lsu_packet(sender, 8U, {lsa});
    other_instance = seal_packet(other_instance, 7U, 100U, key);
    REQUIRE(verifier.verify(
                other_instance.data(),
                other_instance.size(),
                source_address())
                .accepted);
}

void test_unknown_and_expired_sa() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x61U, 0x62U};
    const Bytes lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x33333333U,
        5U,
        0x80000006U,
        make_router_lsa_payload(0U));

    ospfv3::VerificationPolicy policy = make_policy(sender, key);
    ospfv3::Ospfv3Verifier unknown_verifier(policy);
    Bytes unknown = make_lsu_packet(sender, 7U, {lsa});
    unknown = seal_packet(unknown, 99U, 1U, key);
    const ospfv3::VerificationResult unknown_result =
        unknown_verifier.verify(
            unknown.data(), unknown.size(), source_address());
    REQUIRE(!unknown_result.accepted);
    REQUIRE(unknown_result.status.code == ospfv3::ErrorCode::UnknownSaId);

    policy.security_associations[8U].key = key;
    policy.security_associations[8U].expired = true;
    ospfv3::Ospfv3Verifier expired_verifier(policy);
    Bytes expired = make_lsu_packet(sender, 7U, {lsa});
    expired = seal_packet(expired, 8U, 1U, key);
    const ospfv3::VerificationResult expired_result =
        expired_verifier.verify(
            expired.data(), expired.size(), source_address());
    REQUIRE(!expired_result.accepted);
    REQUIRE(expired_result.status.code == ospfv3::ErrorCode::ExpiredSaId);
}

void test_lsa_bit_flip_fails_checksum() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x71U, 0x72U};
    Bytes lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x44444444U,
        5U,
        0x80000007U,
        make_router_lsa_payload(0U));
    lsa[21U] ^= 0x01U;
    REQUIRE(!ospfv3::verify_lsa_checksum(lsa.data(), lsa.size()));

    Bytes packet = make_lsu_packet(sender, 7U, {lsa});
    packet = seal_packet(packet, 7U, 7U, key);
    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult result =
        verifier.verify(packet.data(), packet.size(), source_address());
    REQUIRE(!result.accepted);
    REQUIRE(result.status.code == ospfv3::ErrorCode::LsaChecksumMismatch);
}

void test_lsa_length_and_reserved_sequence() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0x81U, 0x82U};

    Bytes malformed = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x55555555U,
        1U,
        0x80000008U,
        make_router_lsa_payload(1U));
    put_u16(
        malformed,
        18U,
        static_cast<std::uint16_t>(malformed.size() + 8U));
    Bytes malformed_packet = make_lsu_packet(sender, 7U, {malformed});
    malformed_packet = seal_packet(malformed_packet, 7U, 8U, key);
    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    const ospfv3::VerificationResult malformed_result =
        verifier.verify(
            malformed_packet.data(),
            malformed_packet.size(),
            source_address());
    REQUIRE(!malformed_result.accepted);
    REQUIRE(malformed_result.status.code ==
            ospfv3::ErrorCode::InvalidLsaLength);

    Bytes reserved = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        0x66666666U,
        1U,
        0x80000000U,
        make_router_lsa_payload(0U));
    Bytes reserved_packet = make_lsu_packet(sender, 7U, {reserved});
    reserved_packet = seal_packet(reserved_packet, 7U, 9U, key);
    const ospfv3::VerificationResult reserved_result =
        verifier.verify(
            reserved_packet.data(),
            reserved_packet.size(),
            source_address());
    REQUIRE(!reserved_result.accepted);
    REQUIRE(reserved_result.status.code ==
            ospfv3::ErrorCode::InvalidLsaSequence);
}

void test_self_originated_max_age_and_batch() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::uint32_t local = 0x01020304U;
    const std::vector<std::uint8_t> key = {0xa1U, 0xa2U, 0xa3U};

    Bytes self_lsa = make_lsa(
        static_cast<std::uint16_t>(ospfv3::LsaType::Router),
        local,
        3600U,
        0x80000009U,
        make_router_lsa_payload(0U));
    Bytes self_packet = make_lsu_packet(sender, 7U, {self_lsa});
    self_packet = seal_packet(self_packet, 7U, 10U, key);

    ospfv3::Ospfv3Verifier self_verifier(make_policy(sender, key));
    const ospfv3::VerificationResult self_result =
        self_verifier.verify(
            self_packet.data(), self_packet.size(), source_address());
    REQUIRE(!self_result.accepted);
    REQUIRE(self_result.status.code ==
            ospfv3::ErrorCode::SelfOriginatedLsa);

    ospfv3::VerificationPolicy batch_policy = make_policy(sender, key);
    batch_policy.max_max_age_lsas_per_update = 2U;
    ospfv3::Ospfv3Verifier batch_verifier(batch_policy);

    std::vector<Bytes> max_age_lsas;
    for (std::uint32_t i = 0; i < 3U; ++i) {
        max_age_lsas.push_back(make_lsa(
            static_cast<std::uint16_t>(ospfv3::LsaType::Router),
            0x70000000U + i,
            3600U,
            0x8000000aU + i,
            make_router_lsa_payload(0U)));
    }
    Bytes batch_packet = make_lsu_packet(sender, 7U, max_age_lsas);
    batch_packet = seal_packet(batch_packet, 7U, 11U, key);
    const ospfv3::VerificationResult batch_result =
        batch_verifier.verify(
            batch_packet.data(), batch_packet.size(), source_address());
    REQUIRE(!batch_result.accepted);
    REQUIRE(batch_result.status.code ==
            ospfv3::ErrorCode::ExcessiveMaxAgeLsa);
}

void test_header_validation() {
    const std::uint32_t sender = 0x0a0b0c0dU;
    const std::vector<std::uint8_t> key = {0xb1U, 0xb2U};
    const ospfv3::Ipv6Address source = source_address();

    Bytes short_packet(kOspfv3HeaderLength - 1U, 0U);
    ospfv3::ParsedOspfv3Packet parsed;
    const ospfv3::Status short_status =
        ospfv3::parse_packet(short_packet.data(), short_packet.size(), parsed);
    REQUIRE(!short_status.ok());
    REQUIRE(short_status.code == ospfv3::ErrorCode::TruncatedPacket);

    Bytes bad_version = make_hello_packet(sender, 7U,
        ospfv3::kOspfv3OptionAuthenticationTrailer);
    bad_version[0] = 2U;
    const ospfv3::Status version_status =
        ospfv3::parse_packet(bad_version.data(), bad_version.size(), parsed);
    REQUIRE(!version_status.ok());
    REQUIRE(version_status.code == ospfv3::ErrorCode::InvalidVersion);

    Bytes small_length = make_hello_packet(sender, 7U,
        ospfv3::kOspfv3OptionAuthenticationTrailer);
    put_u16(small_length, 2U, 15U);
    const ospfv3::Status length_status =
        ospfv3::parse_packet(small_length.data(), small_length.size(), parsed);
    REQUIRE(!length_status.ok());
    REQUIRE(length_status.code == ospfv3::ErrorCode::InvalidPacketLength);

    Bytes bad_type = make_hello_packet(sender, 7U,
        ospfv3::kOspfv3OptionAuthenticationTrailer);
    bad_type[1] = 6U;
    const ospfv3::Status type_status =
        ospfv3::parse_packet(bad_type.data(), bad_type.size(), parsed);
    REQUIRE(!type_status.ok());
    REQUIRE(type_status.code == ospfv3::ErrorCode::InvalidPacketType);

    ospfv3::Ospfv3Verifier verifier(make_policy(sender, key));
    Bytes hello = make_hello_packet(sender, 7U,
        ospfv3::kOspfv3OptionAuthenticationTrailer);
    hello = seal_packet(hello, 7U, 12U, key);
    REQUIRE(verifier.verify(hello.data(), hello.size(), source).accepted);
}

void run_test(const char* name, void (*test_function)()) {
    test_function();
    std::cout << "[PASS] " << name << '\n';
}

}  // namespace

int main() {
    try {
        run_test("SHA-256 FIPS vectors", test_sha256_vectors);
        run_test("HMAC-SHA-256 RFC 4231 vectors", test_hmac_vectors);
        run_test("valid OSPFv3 + RFC 7166 HMAC", test_valid_packet_and_fletcher);
        run_test("RFC 7166 digest construction", test_rfc7166_digest_construction);
        run_test("supported LSA payload parsing", test_supported_lsa_payloads);
        run_test("missing AT downgrade", test_missing_authentication_trailer);
        run_test("AT-bit mismatch", test_authentication_bit_mismatch);
        run_test("LLS/AT consistency", test_lls_bit_mismatch_and_valid_lls);
        run_test("length and digest tampering", test_length_and_authentication_tampering);
        run_test("replay and replay-window isolation", test_sequence_replay_and_isolation);
        run_test("unknown and expired SA", test_unknown_and_expired_sa);
        run_test("Fletcher-16 tamper", test_lsa_bit_flip_fails_checksum);
        run_test("LSA length and reserved sequence", test_lsa_length_and_reserved_sequence);
        run_test("self-originated MaxAge and batch", test_self_originated_max_age_and_batch);
        run_test("header validation", test_header_validation);
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }

    std::cout << "All OSPFv3 security tests passed.\n";
    return 0;
}
