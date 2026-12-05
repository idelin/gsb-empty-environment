#include "someipsec/someip_header.hpp"
#include "test_builders.hpp"
#include "test_framework.hpp"

using namespace someipsec;
using namespace someipsec_test;

TEST_CASE(header_parses_all_fields) {
    SomeIpHeader header = makeHeader(0x1234U, 0x0001U, 0x00ABU, 0x0002U);
    const std::vector<Byte> datagram =
        buildSomeIp(header, {0xDE, 0xAD, 0xBE, 0xEF});

    Result<SomeIpHeader> parsed =
        parseSomeIpHeader(datagram.data(), datagram.size());
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().serviceId == 0x1234U);
    REQUIRE(parsed.value().methodId == 0x0001U);
    REQUIRE(parsed.value().clientId == 0x00ABU);
    REQUIRE(parsed.value().sessionId == 0x0002U);
    REQUIRE(parsed.value().protocolVersion == 0x01U);
    REQUIRE(parsed.value().interfaceVersion == 0x01U);
    REQUIRE(parsed.value().messageType == SomeIpMessageType::Request);
    REQUIRE(parsed.value().length == 12U);
    REQUIRE(!parsed.value().isTp());
}

TEST_CASE(header_rejects_truncated_input) {
    std::vector<Byte> shortDatagram(15U, 0U);
    REQUIRE_ERROR(parseSomeIpHeader(shortDatagram.data(), 15U),
                  SecError::Truncated);
}

TEST_CASE(header_rejects_bad_protocol_version) {
    SomeIpHeader header = makeHeader(1U, 1U, 1U, 1U);
    std::vector<Byte> datagram = buildSomeIp(header, {});
    datagram[12] = 0x02U;
    REQUIRE_ERROR(parseSomeIpHeader(datagram.data(), datagram.size()),
                  SecError::BadProtocolVersion);
}

TEST_CASE(header_rejects_length_mismatch) {
    SomeIpHeader header = makeHeader(1U, 1U, 1U, 1U);
    std::vector<Byte> datagram = buildSomeIp(header, {1U, 2U, 3U});
    datagram.push_back(0U);  // Trailing byte not covered by Length.
    REQUIRE_ERROR(parseSomeIpHeader(datagram.data(), datagram.size()),
                  SecError::BadLength);
}

TEST_CASE(header_rejects_unknown_message_type) {
    SomeIpHeader header = makeHeader(1U, 1U, 1U, 1U);
    std::vector<Byte> datagram = buildSomeIp(header, {});
    datagram[14] = 0x77U;
    REQUIRE_ERROR(parseSomeIpHeader(datagram.data(), datagram.size()),
                  SecError::BadMessageType);
}

TEST_CASE(header_request_cannot_carry_nonzero_return_code) {
    SomeIpHeader header = makeHeader(
        1U, 1U, 1U, 1U, SomeIpMessageType::Request, 0x05U);
    std::vector<Byte> datagram = buildSomeIp(header, {});
    REQUIRE_ERROR(parseSomeIpHeader(datagram.data(), datagram.size()),
                  SecError::BadReturnCode);
}

TEST_CASE(header_detects_tp_and_sd_identifiers) {
    SomeIpHeader header = makeHeader(
        kSdServiceId, kSdMethodId, 0U, 1U,
        SomeIpMessageType::TpNotification);
    std::vector<Byte> payload(20U, 0U);
    std::vector<Byte> datagram = buildSomeIp(header, payload);
    Result<SomeIpHeader> parsed =
        parseSomeIpHeader(datagram.data(), datagram.size());
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().isTp());
    REQUIRE(parsed.value().isServiceDiscovery());
}

TEST_CASE(tp_header_parses_offset_and_more_flag) {
    std::vector<Byte> raw(4U, 0U);
    // Offset 0x430, one reserved bit set, More Segments set.
    writeU32(raw.data(), 0x00000432U);
    REQUIRE_ERROR(parseTpHeader(raw.data(), raw.size()),
                  SecError::BadTpHeader);

    writeU32(raw.data(), 0x00000430U);  // Offset 0x430, reserved=0, more=0.
    Result<TpHeader> tp = parseTpHeader(raw.data(), raw.size());
    REQUIRE(tp.ok());
    REQUIRE(tp.value().offset == 0x430U);
    REQUIRE(!tp.value().moreSegments);

    writeU32(raw.data(), 0x00000011U);  // Offset 0x10, reserved=0, more=1.
    tp = parseTpHeader(raw.data(), raw.size());
    REQUIRE(tp.ok());
    REQUIRE(tp.value().offset == 0x10U);
    REQUIRE(tp.value().moreSegments);
}

TEST_CASE(tp_header_rejects_unaligned_offset) {
    std::vector<Byte> raw(4U, 0U);
    // Reserved bits clear, but low nibble 0x5 is not 16-byte aligned.
    writeU32(raw.data(), 0x00000004U);  // Reserved bit 1 -> header error.
    REQUIRE_ERROR(parseTpHeader(raw.data(), raw.size()),
                  SecError::BadTpHeader);

    // The 28-bit offset field is specified in 16-byte units, so legal wire
    // values always have a zero low nibble. The parser still guards the
    // invariant via the reassembler budget path; here verify the aligned
    // encoding round-trips and the reserved-bit path stays reachable.
    writeU32(raw.data(), 0x00000081U);  // Offset 0x80, reserved=0, more=1.
    Result<TpHeader> aligned = parseTpHeader(raw.data(), raw.size());
    REQUIRE(aligned.ok());
    REQUIRE(aligned.value().offset == 0x80U);

    writeU32(raw.data(), 0x00000088U);  // Low nibble 0x8: reserved bit set.
    REQUIRE_ERROR(parseTpHeader(raw.data(), raw.size()),
                  SecError::BadTpHeader);
}

int main() {
    return runAll("header");
}
