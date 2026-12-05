#include "nsh_guard/nsh_guard.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;
constexpr std::int64_t kNow = 1700000000LL;

#define NSH_CHECK(condition)                                                                       \
    do {                                                                                           \
        ++g_check_count;                                                                           \
        if (!(condition)) {                                                                        \
            ++g_failure_count;                                                                     \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition << '\n'; \
        }                                                                                          \
    } while (0)

#define NSH_CHECK_EQ(actual, expected)                                                             \
    do {                                                                                           \
        const auto nsh_actual = (actual);                                                          \
        const auto nsh_expected = (expected);                                                      \
        ++g_check_count;                                                                           \
        if (!(nsh_actual == nsh_expected)) {                                                       \
            ++g_failure_count;                                                                     \
            std::cerr << "CHECK_EQ failed: " << __FILE__ << ':' << __LINE__ << " " #actual         \
                      << " != " #expected << '\n';                                                 \
        }                                                                                          \
    } while (0)

#define NSH_CHECK_CODE(expression, expected_code)                                                  \
    do {                                                                                           \
        const nshguard::Status nsh_status = (expression);                                          \
        ++g_check_count;                                                                           \
        if (nsh_status.code != nshguard::ErrorCode::expected_code) {                               \
            ++g_failure_count;                                                                     \
            std::cerr << "CHECK_CODE failed: " << __FILE__ << ':' << __LINE__                      \
                      << " expected " #expected_code << ", got "                                   \
                      << nshguard::errorCodeName(nsh_status.code) << ": "                          \
                      << nsh_status.message << '\n';                                               \
        }                                                                                          \
    } while (0)

#define NSH_CHECK_OK(expression) NSH_CHECK_CODE(expression, Ok)

nshguard::Tlv makePolicyTlv() {
    nshguard::Tlv policy;
    policy.metadata_class = nshguard::POLICY_CONTEXT_CLASS;
    policy.type = nshguard::POLICY_CONTEXT_TYPE;
    policy.critical = true;
    policy.value = nshguard::hexDecode("01020304");
    return policy;
}

nshguard::Bytes testMacKey() {
    return nshguard::hexDecode(
        "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
}

nshguard::NshPacket protectedBasePacket() {
    nshguard::NshPacket packet;
    packet.version = 0;
    packet.oam = false;
    packet.u_bit = 0;
    packet.ttl = 63;
    packet.md_type = static_cast<std::uint8_t>(nshguard::MdType::VariableTlv);
    packet.next_protocol = static_cast<std::uint8_t>(nshguard::NextProtocol::Ipv4);
    packet.spi = 0x0A0B0CU;
    packet.si = 10;
    packet.payload = nshguard::hexDecode("450000200001000040060000");
    packet.tlvs.push_back(makePolicyTlv());
    return packet;
}

nshguard::Bytes sampleTlvFrame() {
    nshguard::NshPacket packet;
    packet.ttl = 63;
    packet.next_protocol = static_cast<std::uint8_t>(nshguard::NextProtocol::Ipv4);
    packet.spi = 0x123456U;
    packet.si = 10;

    nshguard::Tlv short_value;
    short_value.metadata_class = nshguard::TLV_CLASS_STANDARD;
    short_value.type = 0x00;
    short_value.value = nshguard::Bytes{static_cast<std::uint8_t>('s'),
                                       static_cast<std::uint8_t>('u'),
                                       static_cast<std::uint8_t>('b')};

    nshguard::Tlv critical_value;
    critical_value.metadata_class = 0x0001U;
    critical_value.critical = true;
    critical_value.type = 0x10U;
    critical_value.value = nshguard::Bytes{0xAAU, 0xBBU, 0xCCU, 0xDDU};

    packet.tlvs.push_back(short_value);
    packet.tlvs.push_back(critical_value);

    nshguard::Bytes frame;
    nshguard::Status status = nshguard::encodeFrame(packet, frame);
    if (!status.ok()) {
        std::cerr << "Failed to build sample frame: " << status.message << '\n';
        std::abort();
    }
    return frame;
}

void testSha256AndHmacVectors() {
    const std::string abc = "abc";
    NSH_CHECK_EQ(nshguard::hexEncode(nshguard::sha256Bytes(
                      reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size())),
                  std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    NSH_CHECK_EQ(nshguard::hexEncode(nshguard::sha256Bytes(
                      reinterpret_cast<const std::uint8_t*>(long_message.data()),
                      long_message.size())),
                  std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    const nshguard::Bytes hmac_key(20, 0x0BU);
    const nshguard::Bytes hmac_message =
        nshguard::Bytes{static_cast<std::uint8_t>('H'), static_cast<std::uint8_t>('i'),
                        static_cast<std::uint8_t>(' '), static_cast<std::uint8_t>('T'),
                        static_cast<std::uint8_t>('h'), static_cast<std::uint8_t>('e'),
                        static_cast<std::uint8_t>('r'), static_cast<std::uint8_t>('e')};
    const nshguard::Bytes full_hmac = nshguard::hmacSha256(hmac_key, hmac_message);
    NSH_CHECK_EQ(nshguard::hexEncode(full_hmac),
                  std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const nshguard::Bytes truncated = nshguard::hmacSha256Tag(
        hmac_key, hmac_message, nshguard::MacAlgorithm::HmacSha256_128);
    NSH_CHECK_EQ(truncated.size(), 16U);
    NSH_CHECK_EQ(nshguard::hexEncode(truncated),
                  std::string("b0344c61d8db38535ca8afceaf0bf12b"));
    NSH_CHECK(nshguard::constantTimeEqual(truncated,
                                           nshguard::hexDecode("b0344c61d8db38535ca8afceaf0bf12b")));
    NSH_CHECK(!nshguard::constantTimeEqual(truncated, nshguard::Bytes(16, 0)));
}

void testMdTypeTwoCodecRoundTrip() {
    const nshguard::Bytes frame = sampleTlvFrame();
    NSH_CHECK_EQ(nshguard::hexEncode(frame),
                  std::string("0fc602011234560a000000037375620000019004aabbccdd"));

    nshguard::ParseResult parsed = nshguard::parseFrame(frame);
    NSH_CHECK_OK(parsed.status);
    const nshguard::NshPacket& packet = parsed.packet;
    NSH_CHECK_EQ(packet.version, 0U);
    NSH_CHECK(!packet.oam);
    NSH_CHECK_EQ(packet.u_bit, 0U);
    NSH_CHECK_EQ(packet.ttl, 63U);
    NSH_CHECK_EQ(packet.declared_length_words, 6U);
    NSH_CHECK_EQ(packet.md_type, 2U);
    NSH_CHECK_EQ(packet.next_protocol, 1U);
    NSH_CHECK_EQ(packet.spi, 0x123456U);
    NSH_CHECK_EQ(packet.si, 10U);
    NSH_CHECK_EQ(packet.tlvs.size(), 2U);
    NSH_CHECK_EQ(packet.payload.size(), 0U);

    NSH_CHECK_EQ(packet.tlvs[0].metadata_class, 0x0000U);
    NSH_CHECK(!packet.tlvs[0].critical);
    NSH_CHECK_EQ(packet.tlvs[0].type, 0x00U);
    NSH_CHECK_EQ(nshguard::hexEncode(packet.tlvs[0].value), std::string("737562"));

    NSH_CHECK_EQ(packet.tlvs[1].metadata_class, 0x0001U);
    NSH_CHECK(packet.tlvs[1].critical);
    NSH_CHECK_EQ(packet.tlvs[1].type, 0x10U);
    NSH_CHECK_EQ(nshguard::hexEncode(packet.tlvs[1].value), std::string("aabbccdd"));

    nshguard::Bytes reencoded;
    NSH_CHECK_OK(nshguard::encodeFrame(packet, reencoded));
    NSH_CHECK_EQ(nshguard::hexEncode(reencoded), nshguard::hexEncode(frame));
}

void testMdTypeOneFixedContext() {
    nshguard::NshPacket packet;
    packet.ttl = 5;
    packet.md_type = static_cast<std::uint8_t>(nshguard::MdType::FixedLength16);
    packet.next_protocol = static_cast<std::uint8_t>(nshguard::NextProtocol::Ipv6);
    packet.spi = 1;
    packet.si = 255;
    for (std::size_t i = 0; i < packet.fixed_context.size(); ++i) {
        packet.fixed_context[i] = static_cast<std::uint8_t>(i);
    }

    nshguard::Bytes frame;
    NSH_CHECK_OK(nshguard::encodeFrame(packet, frame));
    NSH_CHECK_EQ(frame.size(), 24U);
    NSH_CHECK_EQ(nshguard::hexEncode(frame),
                  std::string("01460102000001ff000102030405060708090a0b0c0d0e0f"));

    nshguard::ParseResult parsed = nshguard::parseFrame(frame);
    NSH_CHECK_OK(parsed.status);
    NSH_CHECK_EQ(parsed.packet.md_type, 1U);
    NSH_CHECK_EQ(parsed.packet.ttl, 5U);
    NSH_CHECK_EQ(parsed.packet.si, 255U);
    NSH_CHECK(std::memcmp(parsed.packet.fixed_context.data(), packet.fixed_context.data(), 16) == 0);
}

void testMalformedBoundariesAndReservedBits() {
    const nshguard::Bytes original = sampleTlvFrame();

    nshguard::Bytes nonzero_padding = original;
    NSH_CHECK_EQ(nonzero_padding.size(), 24U);
    nonzero_padding[15] = 0x01U;
    NSH_CHECK_CODE(nshguard::parseFrame(nonzero_padding).status, NonZeroPadding);

    nshguard::Bytes u_set = original;
    u_set[0] |= 0x10U;
    NSH_CHECK_CODE(nshguard::parseFrame(u_set).status, ReservedBitSet);

    nshguard::Bytes tlv_length_reserved = original;
    tlv_length_reserved[11] |= 0x80U;
    NSH_CHECK_CODE(nshguard::parseFrame(tlv_length_reserved).status, TlvLengthReserved);

    nshguard::Bytes base_reserved_nibble = original;
    base_reserved_nibble[2] |= 0xF0U;
    NSH_CHECK_CODE(nshguard::parseFrame(base_reserved_nibble).status, ReservedBitSet);

    nshguard::Bytes length_mismatch = original;
    length_mismatch.insert(length_mismatch.end(), {0xDEU, 0xADU, 0xBEU, 0xEFU});
    length_mismatch[1] = static_cast<std::uint8_t>((length_mismatch[1] & 0xC0U) | 7U);
    NSH_CHECK(!nshguard::parseFrame(length_mismatch).status.ok());

    nshguard::NshPacket unknown_critical_packet;
    unknown_critical_packet.spi = 1;
    unknown_critical_packet.si = 1;
    unknown_critical_packet.tlvs.push_back(
        nshguard::Tlv{0x2000U, true, 0x7FU, nshguard::Bytes{0x01U, 0x02U}});
    nshguard::Bytes unknown_critical_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(unknown_critical_packet, unknown_critical_frame));
    NSH_CHECK_CODE(nshguard::parseFrame(unknown_critical_frame).status, CriticalUnknownTlv);

    nshguard::NshPacket unknown_noncritical_packet;
    unknown_noncritical_packet.spi = 1;
    unknown_noncritical_packet.si = 1;
    unknown_noncritical_packet.tlvs.push_back(
        nshguard::Tlv{0x2000U, false, 0x7EU, nshguard::Bytes{0x01U, 0x02U}});
    nshguard::Bytes unknown_noncritical_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(unknown_noncritical_packet, unknown_noncritical_frame));
    nshguard::ParseResult unknown_parsed = nshguard::parseFrame(unknown_noncritical_frame);
    NSH_CHECK_OK(unknown_parsed.status);
    NSH_CHECK_EQ(unknown_parsed.packet.tlvs.size(), 1U);
    NSH_CHECK(!unknown_parsed.packet.tlvs[0].critical);
}

void testTlvSmugglingRejection() {
    nshguard::MacInfo mac_one;
    mac_one.key_id = 0x1111U;
    mac_one.mode = nshguard::MacMode::ImmutableHeadersAndMetadata;
    mac_one.algorithm = nshguard::MacAlgorithm::HmacSha256_128;
    nshguard::Bytes mac_value_one;
    NSH_CHECK_OK(nshguard::encodeMacValue(mac_one, mac_value_one, true));

    nshguard::MacInfo mac_two;
    mac_two.key_id = 0x2222U;
    mac_two.mode = nshguard::MacMode::HeadersMetadataAndPayload;
    mac_two.algorithm = nshguard::MacAlgorithm::HmacSha256_256;
    nshguard::Bytes mac_value_two;
    NSH_CHECK_OK(nshguard::encodeMacValue(mac_two, mac_value_two, true));

    nshguard::NshPacket double_mac_packet;
    double_mac_packet.spi = 0x000123U;
    double_mac_packet.si = 1;
    double_mac_packet.ttl = 63;
    double_mac_packet.tlvs.push_back(
        nshguard::Tlv{nshguard::TLV_CLASS_STANDARD, true,
                      nshguard::TLV_TYPE_MAC_RFC9145_MAC1, mac_value_one});
    double_mac_packet.tlvs.push_back(
        nshguard::Tlv{nshguard::TLV_CLASS_STANDARD, true,
                      nshguard::TLV_TYPE_MAC_RFC9145_MAC2, mac_value_two});
    nshguard::Bytes double_mac_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(double_mac_packet, double_mac_frame));
    NSH_CHECK_CODE(nshguard::parseFrame(double_mac_frame).status, DuplicateMacTlv);

    nshguard::NshPacket duplicate_policy_packet;
    duplicate_policy_packet.spi = 0x000123U;
    duplicate_policy_packet.si = 1;
    duplicate_policy_packet.ttl = 63;
    duplicate_policy_packet.tlvs.push_back(makePolicyTlv());
    duplicate_policy_packet.tlvs.push_back(makePolicyTlv());
    nshguard::Bytes duplicate_policy_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(duplicate_policy_packet, duplicate_policy_frame));
    NSH_CHECK_CODE(nshguard::parseFrame(duplicate_policy_frame).status, DuplicateSingletonTlv);
}

void testRfc9145ModeOneAndModeTwo() {
    const nshguard::Bytes key = testMacKey();
    const nshguard::NshPacket base = protectedBasePacket();

    nshguard::Bytes mode_one_frame;
    nshguard::MacInfo mode_one_mac;
    NSH_CHECK_OK(nshguard::protectFrame(
        base, key, 0x4242U, nshguard::MacMode::ImmutableHeadersAndMetadata,
        nshguard::MacAlgorithm::HmacSha256_128, mode_one_frame, &mode_one_mac));
    NSH_CHECK_EQ(mode_one_mac.tag.size(), 16U);

    nshguard::ParseResult mode_one_parsed = nshguard::parseFrame(mode_one_frame);
    NSH_CHECK_OK(mode_one_parsed.status);
    NSH_CHECK_EQ(mode_one_parsed.packet.tlvs.size(), 2U);
    NSH_CHECK(mode_one_parsed.packet.tlvs.back().critical);
    NSH_CHECK_EQ(mode_one_parsed.packet.tlvs.back().type,
                  nshguard::TLV_TYPE_MAC_RFC9145_MAC1);

    nshguard::MacInfo mode_one_verified;
    NSH_CHECK_OK(nshguard::verifyMac(mode_one_frame, key, mode_one_verified));
    NSH_CHECK_EQ(mode_one_verified.key_id, 0x4242U);
    NSH_CHECK(mode_one_verified.mode == nshguard::MacMode::ImmutableHeadersAndMetadata);
    NSH_CHECK(mode_one_verified.algorithm == nshguard::MacAlgorithm::HmacSha256_128);
    NSH_CHECK_EQ(nshguard::hexEncode(mode_one_verified.tag),
                  nshguard::hexEncode(mode_one_mac.tag));

    const std::size_t mode_one_header =
        static_cast<std::size_t>(mode_one_frame[1] & 0x3FU) * 4U;
    NSH_CHECK(mode_one_header < mode_one_frame.size());

    nshguard::Bytes mode_one_payload_tampered = mode_one_frame;
    mode_one_payload_tampered[mode_one_header] ^= 0xFFU;
    NSH_CHECK_OK(nshguard::verifyMac(mode_one_payload_tampered, key, mode_one_verified));

    nshguard::Bytes mode_one_metadata_tampered = mode_one_frame;
    mode_one_metadata_tampered[12] ^= 0x01U;
    NSH_CHECK_CODE(nshguard::verifyMac(mode_one_metadata_tampered, key, mode_one_verified),
                   MacMismatch);

    nshguard::Bytes mode_one_spi_tampered = mode_one_frame;
    mode_one_spi_tampered[4] ^= 0x01U;
    NSH_CHECK_CODE(nshguard::verifyMac(mode_one_spi_tampered, key, mode_one_verified),
                   MacMismatch);

    nshguard::Bytes mode_one_mutable_changed = mode_one_frame;
    nshguard::setTtlWire(mode_one_mutable_changed, 0);
    nshguard::setSiWire(mode_one_mutable_changed, 200);
    NSH_CHECK_OK(nshguard::verifyMac(mode_one_mutable_changed, key, mode_one_verified));

    nshguard::Bytes mode_two_frame;
    nshguard::MacInfo mode_two_mac;
    NSH_CHECK_OK(nshguard::protectFrame(
        base, key, 0x4343U, nshguard::MacMode::HeadersMetadataAndPayload,
        nshguard::MacAlgorithm::HmacSha256_256, mode_two_frame, &mode_two_mac));
    NSH_CHECK_EQ(mode_two_mac.tag.size(), 32U);

    nshguard::MacInfo mode_two_verified;
    NSH_CHECK_OK(nshguard::verifyMac(mode_two_frame, key, mode_two_verified));
    NSH_CHECK(mode_two_verified.mode == nshguard::MacMode::HeadersMetadataAndPayload);
    NSH_CHECK(mode_two_verified.algorithm == nshguard::MacAlgorithm::HmacSha256_256);

    const std::size_t mode_two_header =
        static_cast<std::size_t>(mode_two_frame[1] & 0x3FU) * 4U;
    NSH_CHECK(mode_two_header < mode_two_frame.size());

    nshguard::Bytes mode_two_payload_tampered = mode_two_frame;
    mode_two_payload_tampered[mode_two_header] ^= 0xFFU;
    NSH_CHECK_CODE(nshguard::verifyMac(mode_two_payload_tampered, key, mode_two_verified),
                   MacMismatch);

    nshguard::Bytes mode_two_metadata_tampered = mode_two_frame;
    mode_two_metadata_tampered[12] ^= 0x01U;
    NSH_CHECK_CODE(nshguard::verifyMac(mode_two_metadata_tampered, key, mode_two_verified),
                   MacMismatch);

    nshguard::Bytes mode_two_spi_tampered = mode_two_frame;
    mode_two_spi_tampered[6] ^= 0x01U;
    NSH_CHECK_CODE(nshguard::verifyMac(mode_two_spi_tampered, key, mode_two_verified),
                   MacMismatch);

    nshguard::Bytes mode_two_mutable_changed = mode_two_frame;
    nshguard::setTtlWire(mode_two_mutable_changed, 1);
    nshguard::setSiWire(mode_two_mutable_changed, 9);
    NSH_CHECK_OK(nshguard::verifyMac(mode_two_mutable_changed, key, mode_two_verified));
}

nshguard::ForwardingGuard buildTenantGuard(nshguard::Bytes key, nshguard::Bytes& secure_frame) {
    nshguard::ForwardingGuard guard;

    nshguard::KeyRecord key_a;
    key_a.key_id = 0x1001U;
    key_a.secret = key;
    key_a.tenant_id = 1;
    key_a.allowed_spis = {0x0A0B0CU};
    key_a.valid_from_unix = 1000;
    key_a.valid_until_unix = 2000000000LL;
    guard.addKey(key_a);

    nshguard::PathRoute route_a;
    route_a.spi = 0x0A0B0CU;
    route_a.tenant_id = 1;
    route_a.minimum_si = 1;
    route_a.entry_si = 10;
    route_a.expected_si = 10;
    route_a.require_exact_si = true;
    route_a.required_mac_mode = 2;
    guard.addRoute(route_a);

    NSH_CHECK_OK(nshguard::protectFrame(
        protectedBasePacket(), key, 0x1001U,
        nshguard::MacMode::HeadersMetadataAndPayload,
        nshguard::MacAlgorithm::HmacSha256_256, secure_frame));
    return guard;
}

void testPathKeyAndPolicyEnforcement() {
    const nshguard::Bytes key = testMacKey();
    nshguard::Bytes secure_frame;
    nshguard::ForwardingGuard guard = buildTenantGuard(key, secure_frame);

    nshguard::InspectionReport report;
    NSH_CHECK_OK(guard.inspectFrame(secure_frame, kNow, &report));
    NSH_CHECK(report.mac_present);
    NSH_CHECK(report.mac_verified);
    NSH_CHECK(report.route != nullptr && report.route->spi == 0x0A0B0CU);
    NSH_CHECK(report.key != nullptr && report.key->key_id == 0x1001U);

    nshguard::Bytes si_increased = secure_frame;
    nshguard::setSiWire(si_increased, 11);
    NSH_CHECK_CODE(guard.inspectFrame(si_increased, kNow), SiIncreased);

    nshguard::Bytes si_wrong_step = secure_frame;
    nshguard::setSiWire(si_wrong_step, 9);
    NSH_CHECK_CODE(guard.inspectFrame(si_wrong_step, kNow), SiNotExpected);

    nshguard::Bytes ttl_zero = secure_frame;
    nshguard::setTtlWire(ttl_zero, 0);
    NSH_CHECK_CODE(guard.inspectFrame(ttl_zero, kNow), TtlExpired);

    nshguard::Bytes forged_spi = secure_frame;
    nshguard::setSpiWire(forged_spi, 0x999999U);
    NSH_CHECK_CODE(guard.inspectFrame(forged_spi, kNow), UnknownSpi);

    nshguard::ForwardingGuard next_hop_guard;
    nshguard::KeyRecord next_key;
    next_key.key_id = 0x1001U;
    next_key.secret = key;
    next_key.allowed_spis = {0x0A0B0CU};
    next_key.valid_from_unix = 1000;
    next_key.valid_until_unix = 2000000000LL;
    next_hop_guard.addKey(next_key);
    nshguard::PathRoute next_route;
    next_route.spi = 0x0A0B0CU;
    next_route.tenant_id = 1;
    next_route.minimum_si = 1;
    next_route.entry_si = 10;
    next_route.expected_si = 9;
    next_hop_guard.addRoute(next_route);

    nshguard::Bytes next_hop_frame = secure_frame;
    nshguard::setSiWire(next_hop_frame, 9);
    NSH_CHECK_OK(next_hop_guard.inspectFrame(next_hop_frame, kNow));

    nshguard::NshPacket tenant_b_packet = protectedBasePacket();
    tenant_b_packet.spi = 0x200002U;
    tenant_b_packet.si = 5;
    nshguard::Bytes cross_tenant_frame;
    NSH_CHECK_OK(nshguard::protectFrame(
        tenant_b_packet, key, 0x1001U,
        nshguard::MacMode::HeadersMetadataAndPayload,
        nshguard::MacAlgorithm::HmacSha256_256, cross_tenant_frame));

    nshguard::PathRoute route_b;
    route_b.spi = 0x200002U;
    route_b.tenant_id = 2;
    route_b.minimum_si = 1;
    route_b.entry_si = 5;
    route_b.expected_si = 5;
    route_b.required_mac_mode = 2;
    guard.addRoute(route_b);
    NSH_CHECK_CODE(guard.inspectFrame(cross_tenant_frame, kNow), KeySpiScopeViolation);

    nshguard::KeyRecord key_b;
    key_b.key_id = 0x2002U;
    key_b.secret = key;
    key_b.tenant_id = 2;
    key_b.allowed_spis = {0x200002U};
    key_b.valid_from_unix = 1000;
    key_b.valid_until_unix = 2000000000LL;
    guard.addKey(key_b);
    nshguard::Bytes legitimate_b_frame;
    NSH_CHECK_OK(nshguard::protectFrame(
        tenant_b_packet, key, 0x2002U,
        nshguard::MacMode::HeadersMetadataAndPayload,
        nshguard::MacAlgorithm::HmacSha256_256, legitimate_b_frame));
    NSH_CHECK_OK(guard.inspectFrame(legitimate_b_frame, kNow));

    nshguard::KeyRecord tenant_mismatch_key;
    tenant_mismatch_key.key_id = 0x5005U;
    tenant_mismatch_key.secret = key;
    tenant_mismatch_key.tenant_id = 2;
    tenant_mismatch_key.allowed_spis = {0x0A0B0CU};
    tenant_mismatch_key.valid_from_unix = 1000;
    tenant_mismatch_key.valid_until_unix = 2000000000LL;
    guard.addKey(tenant_mismatch_key);
    nshguard::Bytes tenant_mismatch_frame;
    NSH_CHECK_OK(nshguard::protectFrame(
        protectedBasePacket(), key, 0x5005U,
        nshguard::MacMode::HeadersMetadataAndPayload,
        nshguard::MacAlgorithm::HmacSha256_256, tenant_mismatch_frame));
    NSH_CHECK_CODE(guard.inspectFrame(tenant_mismatch_frame, kNow),
                   KeySpiScopeViolation);

    nshguard::KeyRegistry time_registry;
    nshguard::KeyRecord future_key;
    future_key.key_id = 0x4004U;
    future_key.secret = key;
    future_key.allowed_spis = {0x400004U};
    future_key.valid_from_unix = kNow + 100;
    future_key.valid_until_unix = 2000000000LL;
    time_registry.addKey(future_key);
    NSH_CHECK_CODE(time_registry.authorizeKey(0x4004U, 0x400004U, kNow),
                   KeyTimeWindowViolation);

    nshguard::ParseResult secure_parsed = nshguard::parseFrame(secure_frame);
    NSH_CHECK_OK(secure_parsed.status);
    nshguard::MacLocation mac_location;
    NSH_CHECK_OK(nshguard::locateMacTlv(secure_frame, secure_parsed.packet, mac_location));
    nshguard::Bytes downgraded_frame = secure_frame;
    downgraded_frame[mac_location.mode_offset] =
        static_cast<std::uint8_t>(nshguard::MacMode::ImmutableHeadersAndMetadata);
    NSH_CHECK_CODE(guard.inspectFrame(downgraded_frame, kNow), MacModeDowngrade);
    nshguard::MacInfo downgraded_mac;
    NSH_CHECK_CODE(nshguard::verifyMac(downgraded_frame, key, downgraded_mac), MacMismatch);

    nshguard::Bytes missing_mac_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(protectedBasePacket(), missing_mac_frame));
    NSH_CHECK_CODE(guard.inspectFrame(missing_mac_frame, kNow), MissingMacTlv);

    nshguard::NshPacket md1_bypass_packet;
    md1_bypass_packet.md_type = static_cast<std::uint8_t>(nshguard::MdType::FixedLength16);
    md1_bypass_packet.ttl = 63;
    md1_bypass_packet.next_protocol =
        static_cast<std::uint8_t>(nshguard::NextProtocol::Ipv4);
    md1_bypass_packet.spi = 0x0A0B0CU;
    md1_bypass_packet.si = 10;
    md1_bypass_packet.fixed_context.fill(0x5AU);
    md1_bypass_packet.payload = nshguard::Bytes{0x45U, 0x00U, 0x00U, 0x00U};
    nshguard::Bytes md1_bypass_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(md1_bypass_packet, md1_bypass_frame));
    NSH_CHECK_CODE(guard.inspectFrame(md1_bypass_frame, kNow), MdTypeOneBypass);

    nshguard::ForwardingGuard oam_guard;
    nshguard::PathRoute oam_route;
    oam_route.spi = 0x400004U;
    oam_route.tenant_id = 4;
    oam_route.minimum_si = 0;
    oam_route.entry_si = 1;
    oam_route.expected_si = 1;
    oam_route.required_mac_mode = 0;
    oam_guard.addRoute(oam_route);

    nshguard::NshPacket disguised_oam;
    disguised_oam.oam = true;
    disguised_oam.ttl = 63;
    disguised_oam.next_protocol =
        static_cast<std::uint8_t>(nshguard::NextProtocol::Ipv4);
    disguised_oam.spi = 0x400004U;
    disguised_oam.si = 1;
    disguised_oam.payload = nshguard::Bytes{static_cast<std::uint8_t>('u'),
                                            static_cast<std::uint8_t>('s'),
                                            static_cast<std::uint8_t>('e'),
                                            static_cast<std::uint8_t>('r')};
    nshguard::Bytes disguised_oam_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(disguised_oam, disguised_oam_frame));
    NSH_CHECK_CODE(oam_guard.inspectFrame(disguised_oam_frame, kNow), OamUserData);

    nshguard::NshPacket empty_oam = disguised_oam;
    empty_oam.payload.clear();
    nshguard::Bytes empty_oam_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(empty_oam, empty_oam_frame));
    NSH_CHECK_OK(oam_guard.inspectFrame(empty_oam_frame, kNow));

    nshguard::NshPacket ioam_oam = disguised_oam;
    ioam_oam.next_protocol = static_cast<std::uint8_t>(nshguard::NextProtocol::Ioam);
    ioam_oam.payload = nshguard::hexDecode("0002000001020304");
    nshguard::Bytes ioam_oam_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(ioam_oam, ioam_oam_frame));
    NSH_CHECK_OK(oam_guard.inspectFrame(ioam_oam_frame, kNow));

    nshguard::NshPacket unknown_oam_protocol = disguised_oam;
    unknown_oam_protocol.next_protocol = 0x10U;
    nshguard::Bytes unknown_oam_frame;
    NSH_CHECK_OK(nshguard::encodeFrame(unknown_oam_protocol, unknown_oam_frame));
    NSH_CHECK_CODE(oam_guard.inspectFrame(unknown_oam_frame, kNow), OamUserData);
}

}  // namespace

int main() {
    testSha256AndHmacVectors();
    testMdTypeTwoCodecRoundTrip();
    testMdTypeOneFixedContext();
    testMalformedBoundariesAndReservedBits();
    testTlvSmugglingRejection();
    testRfc9145ModeOneAndModeTwo();
    testPathKeyAndPolicyEnforcement();

    std::cout << "NSH guard tests: " << g_check_count << " checks, " << g_failure_count
              << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
