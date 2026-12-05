#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace eigrpsec;
using namespace eigrpsec_test;

EIGRP_TEST_CASE(checksum_rfc1071_example_and_odd_length) {
    // RFC 1071 worked example: 0001 f203 f4f5 f6f7 -> checksum 0x220d.
    const uint8_t example[] = {0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7};
    CHECK_EQ(ipOnesComplementChecksum(example, sizeof(example)), uint16_t{0x220d});

    // Appending the checksum word makes the one's-complement sum all ones.
    uint8_t withChecksum[] = {0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7,
                              0x22, 0x0d};
    CHECK_EQ(ipOnesComplementChecksum(withChecksum, sizeof(withChecksum)), uint16_t{0x0000});

    // Odd-length buffer is accepted without out-of-bounds access.
    const uint8_t odd[] = {0xaa, 0xbb, 0xcc};
    const uint16_t oddChecksum = ipOnesComplementChecksum(odd, sizeof(odd));
    CHECK(oddChecksum != 0);
}

EIGRP_TEST_CASE(valid_hello_roundtrip_and_checksum) {
    const EigrpHeader header = makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello),
                                          0, 0, 0, 100, 0);
    std::vector<Tlv> tlvs;
    tlvs.push_back(makeParametersTlv(1, 0, 1, 0, 0, 0, 15));

    const std::vector<uint8_t> packet = buildEigrpPacket(header, tlvs, true);
    CHECK_EQ(packet.size(), 20u + 22u);

    const ParseResult result = parseEigrpPacket(packet);
    CHECK(result.valid);
    if (result.valid) {
        CHECK_EQ(result.packet.header.version, uint8_t{2});
        CHECK_EQ(result.packet.header.opcode, uint8_t{5});
        CHECK_EQ(result.packet.header.autonomousSystem, uint16_t{100});
        CHECK_EQ(result.packet.header.virtualRouterId, uint16_t{0});
        CHECK_EQ(result.packet.tlvs.size(), 1u);
        CHECK_EQ(result.packet.tlvs[0].type, uint16_t{0x0001});
        CHECK_EQ(result.packet.tlvs[0].length, uint16_t{22});
        CHECK_EQ(result.packet.authenticationTlvIndex, static_cast<std::size_t>(-1));
    }
}

EIGRP_TEST_CASE(checksum_tamper_is_detected) {
    const std::vector<uint8_t> packet =
        buildEigrpPacket(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)),
                          {makeParametersTlv()}, true);

    std::vector<uint8_t> tampered = packet;
    tampered[25] ^= 0x01; // flip a byte inside the Parameters TLV value
    const ParseResult result = parseEigrpPacket(tampered);
    CHECK(!result.valid);
    CHECK_EQ(result.error.code, ParseErrorCode::BadChecksum);

    // Flipping a header sequence byte is also caught by the checksum.
    tampered = packet;
    tampered[8] ^= 0x80;
    CHECK_EQ(parseEigrpPacket(tampered).error.code, ParseErrorCode::BadChecksum);

    // Recomputing the unkeyed checksum makes framing valid again; the HMAC
    // layer (tested separately) is what blocks such an attacker.
    patchEigrpChecksum(tampered);
    CHECK(parseEigrpPacket(tampered).valid);
}

EIGRP_TEST_CASE(reject_bad_version_opcode_and_short_header) {
    std::vector<uint8_t> packet =
        buildEigrpPacket(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)), {}, true);
    packet[0] = 1; // Version must be 2
    CHECK_EQ(parseEigrpPacket(packet, false).error.code, ParseErrorCode::BadVersion);

    packet = buildEigrpPacket(makeHeader(99), {}, false);
    CHECK_EQ(parseEigrpPacket(packet, false).error.code, ParseErrorCode::BadOpcode);

    const std::vector<uint8_t> shortPacket(12, 0);
    CHECK_EQ(parseEigrpPacket(shortPacket).error.code, ParseErrorCode::PacketTooShort);
    CHECK_EQ(parseEigrpPacket(nullptr, 0).error.code, ParseErrorCode::PacketTooShort);
}

EIGRP_TEST_CASE(tlv_length_bounds_and_exact_alignment) {
    // TLV Length < 4.
    std::vector<uint8_t> badLength = encodeEigrpHeader(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)));
    const std::vector<uint8_t> tinyTlv = rawTlv(kTlvParameters, 3, {0x01});
    badLength.insert(badLength.end(), tinyTlv.begin(), tinyTlv.end());
    CHECK_EQ(parseEigrpPacket(badLength, false).error.code,
             ParseErrorCode::TlvLengthTooSmall);

    // TLV claims more bytes than the packet contains (nested overrun).
    std::vector<uint8_t> overrun = encodeEigrpHeader(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)));
    const std::vector<uint8_t> overrunTlv = rawTlv(kTlvParameters, 100, {0, 0});
    overrun.insert(overrun.end(), overrunTlv.begin(), overrunTlv.end());
    CHECK_EQ(parseEigrpPacket(overrun, false).error.code, ParseErrorCode::TlvOverrun);

    // A residual 1-3 byte tail after a well-formed TLV sequence cannot form
    // another TLV header and is rejected (exact end alignment enforced).
    std::vector<uint8_t> trailing = buildEigrpPacket(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)), {makeParametersTlv()}, true);
    trailing.push_back(0xde);
    CHECK_EQ(parseEigrpPacket(trailing).error.code, ParseErrorCode::TlvHeaderTruncated);

    // Fewer than 4 bytes remain for a TLV header.
    std::vector<uint8_t> truncatedHeader = encodeEigrpHeader(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)));
    truncatedHeader.push_back(0x00);
    truncatedHeader.push_back(0x01);
    CHECK_EQ(parseEigrpPacket(truncatedHeader, false).error.code,
             ParseErrorCode::TlvHeaderTruncated);

    // A TLV whose declared length ends exactly at the packet end is accepted.
    const std::vector<uint8_t> exact = buildEigrpPacket(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)),
        {Tlv{kTlvSequence, {0x00, 0x00, 0x00, 0x01}}}, true);
    CHECK(parseEigrpPacket(exact).valid);
}

EIGRP_TEST_CASE(duplicate_authentication_tlv_rejected) {
    const Key key = makeKey(1, "secret");
    const std::vector<uint8_t> signedPacket =
        signHello(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)),
                  {makeParametersTlv()}, srcA(), key, 1);

    // Append a second, structurally valid Authentication TLV (dummy digest).
    AuthTlv second;
    second.authType = kAuthTypeSha256;
    second.keySize = kSha256DigestLength;
    second.keyId = 2;
    second.keySequence = 2;
    second.digest.assign(32, 0x77);
    std::vector<uint8_t> duplicated = signedPacket;
    const std::vector<uint8_t> secondTlv = second.encode();
    duplicated.insert(duplicated.end(), secondTlv.begin(), secondTlv.end());
    patchEigrpChecksum(duplicated);

    const ParseResult result = parseEigrpPacket(duplicated);
    CHECK(!result.valid);
    CHECK_EQ(result.error.code, ParseErrorCode::DuplicateAuthenticationTlv);
}

EIGRP_TEST_CASE(authentication_tlv_internal_truncation_rejected) {
    // Outer TLV is frame-consistent but Key Size (32) disagrees with the
    // 10 digest bytes actually present.
    std::vector<uint8_t> value;
    auto appendBe16 = [&](uint16_t v) {
        value.push_back(static_cast<uint8_t>(v >> 8));
        value.push_back(static_cast<uint8_t>(v & 0xff));
    };
    auto appendBe32 = [&](uint32_t v) {
        value.push_back(static_cast<uint8_t>(v >> 24));
        value.push_back(static_cast<uint8_t>(v >> 16));
        value.push_back(static_cast<uint8_t>(v >> 8));
        value.push_back(static_cast<uint8_t>(v & 0xff));
    };
    appendBe16(kAuthTypeSha256);
    appendBe16(32);                 // claims 32 digest octets
    appendBe32(1);                  // Key ID
    appendBe32(1);                  // Key Sequence
    value.insert(value.end(), 8, 0); // reserved
    value.insert(value.end(), 10, 0xab); // only 10 digest octets

    std::vector<uint8_t> packet = encodeEigrpHeader(
        makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)));
    const std::vector<uint8_t> authTlv = rawTlv(kAuthTlvType,
                                                 static_cast<uint16_t>(4 + value.size()),
                                                 value);
    packet.insert(packet.end(), authTlv.begin(), authTlv.end());
    patchEigrpChecksum(packet);

    const ParseResult parsed = parseEigrpPacket(packet);
    CHECK(parsed.valid); // framing itself is consistent
    AuthTlv decoded;
    std::string error;
    CHECK(!decodeAuthTlv(parsed.packet.tlvs[parsed.packet.authenticationTlvIndex], decoded,
                         error));
}

EIGRP_TEST_CASE(opcode_names_cover_required_set) {
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::Update)), std::string("Update"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::Request)), std::string("Request"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::Query)), std::string("Query"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::Reply)), std::string("Reply"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::Hello)), std::string("Hello"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::SiaQuery)), std::string("SIA-Query"));
    CHECK_EQ(std::string(opcodeName(EigrpOpcode::SiaReply)), std::string("SIA-Reply"));
    CHECK(isInitUpdate(makeHeader(static_cast<uint8_t>(EigrpOpcode::Update), kFlagInit)));
    CHECK(!isInitUpdate(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello), kFlagInit)));
}
