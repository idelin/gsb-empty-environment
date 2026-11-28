#include "test_support.hpp"

#include "quic_gateway/quic.hpp"
#include "quic_gateway/version_negotiation.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using quic_gateway::PacketType;
using quic_gateway::ParseError;
using quic_gateway::QuicVersion;
using quic_gateway::ByteView;
using quic_gateway::ConnectionId;

void check_long_type(QuicVersion version, PacketType type) {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U, 0x04U});
    const std::vector<quic_gateway::Byte> token{0xaaU, 0xbbU};
    const std::vector<quic_gateway::Byte> packet =
        test_support::build_long_packet(version, type, dcid, scid, token,
                                        8U);
    const quic_gateway::ParseResult parsed =
        test_support::parse_packet(packet, false);
    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 1U);
    if (parsed.ok() && parsed.packets.size() == 1U) {
        CHECK(parsed.packets[0].type == type);
        CHECK(parsed.packets[0].version == version);
        CHECK(parsed.packets[0].dcid == dcid);
        CHECK(parsed.packets[0].scid == scid);
        CHECK(parsed.packets[0].packet_length == packet.size());
    }
}

void test_v1_packet_types() {
    check_long_type(QuicVersion::Version1, PacketType::Initial);
    check_long_type(QuicVersion::Version1, PacketType::ZeroRtt);
    check_long_type(QuicVersion::Version1, PacketType::Handshake);
    check_long_type(QuicVersion::Version1, PacketType::Retry);
}

void test_v2_packet_types_are_remapped() {
    check_long_type(QuicVersion::Version2, PacketType::Retry);
    check_long_type(QuicVersion::Version2, PacketType::Initial);
    check_long_type(QuicVersion::Version2, PacketType::ZeroRtt);
    check_long_type(QuicVersion::Version2, PacketType::Handshake);
}

void test_initial_token_and_payload_boundaries() {
    const ConnectionId dcid = test_support::make_cid({0x10U, 0x20U});
    const ConnectionId scid = test_support::make_cid({0x30U});
    const std::vector<quic_gateway::Byte> token{
        0xdeU, 0xadU, 0xbeU, 0xefU};
    const std::vector<quic_gateway::Byte> packet =
        test_support::build_initial(QuicVersion::Version1, dcid, scid, token,
                                    11U);
    const quic_gateway::ParseResult parsed =
        test_support::parse_packet(packet, false);
    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 1U);
    if (parsed.ok() && parsed.packets.size() == 1U) {
        const auto& header = parsed.packets[0];
        CHECK(header.token.size() == token.size());
        for (std::size_t i = 0; i < token.size(); ++i) {
            CHECK(header.token[i] == token[i]);
        }
        CHECK(header.payload_length == 11U);
        CHECK(header.payload_offset + header.payload_length ==
              packet.size());
        CHECK(header.token.size() == 4U);
    }
}

void test_lengths_and_fixed_bit_are_strict() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U});

    std::vector<quic_gateway::Byte> invalid_length{
        0xcfU, 0x00U, 0x00U, 0x00U, 0x01U, 0x01U, 0x01U, 0x00U, 0x00U};
    const std::vector<quic_gateway::Byte> invalid_length_bytes =
        test_support::encode_varint(100U);
    invalid_length.insert(invalid_length.end(),
                          invalid_length_bytes.begin(),
                          invalid_length_bytes.end());
    const auto invalid_length_result =
        test_support::parse_packet(invalid_length, false);
    CHECK(!invalid_length_result.ok());
    CHECK(invalid_length_result.error == ParseError::InvalidLength);

    std::vector<quic_gateway::Byte> huge_token{
        0xcfU, 0x00U, 0x00U, 0x00U, 0x01U, 0x01U, 0x01U, 0x00U};
    const std::vector<quic_gateway::Byte> huge_token_length =
        test_support::encode_varint(1ULL << 40U);
    huge_token.insert(huge_token.end(), huge_token_length.begin(),
                      huge_token_length.end());
    const auto huge_token_result =
        test_support::parse_packet(huge_token, false);
    CHECK(!huge_token_result.ok());
    CHECK(huge_token_result.error == ParseError::InvalidTokenLength);

    std::vector<quic_gateway::Byte> non_minimal{
        0xcfU, 0x00U, 0x00U, 0x00U, 0x01U, 0x01U, 0x01U, 0x00U, 0x00U,
        0x80U, 0x00U, 0x00U, 0x05U};
    const auto non_minimal_result =
        test_support::parse_packet(non_minimal, false);
    CHECK(!non_minimal_result.ok());
    CHECK(non_minimal_result.error == ParseError::NonMinimalVarint);

    std::vector<quic_gateway::Byte> packet = test_support::build_long_packet(
        QuicVersion::Version1, PacketType::Handshake, dcid, scid, {}, 7U);
    packet[0] = static_cast<quic_gateway::Byte>(packet[0] & 0xbfU);
    const auto bad_fixed = test_support::parse_packet(packet, false);
    CHECK(!bad_fixed.ok());
    CHECK(bad_fixed.error == ParseError::InvalidFixedBit);

    std::vector<quic_gateway::Byte> unsupported{
        0xc3U, 0x00U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U};
    const auto unsupported_result =
        test_support::parse_packet(unsupported, false);
    CHECK(!unsupported_result.ok());
    CHECK(unsupported_result.error == ParseError::UnsupportedVersion);
}

void test_connection_id_length_limits() {
    std::vector<quic_gateway::Byte> long_dcid{
        0xcfU, 0x00U, 0x00U, 0x00U, 0x01U, 0x15U};
    long_dcid.insert(long_dcid.end(), 21U, 0x11U);
    long_dcid.push_back(0U);
    long_dcid.push_back(0U);
    const auto result = test_support::parse_packet(long_dcid, false);
    CHECK(!result.ok());
    CHECK(result.error == ParseError::InvalidDcidLength);

    std::vector<quic_gateway::Byte> long_scid{
        0xcfU, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x15U};
    long_scid.insert(long_scid.end(), 21U, 0x22U);
    long_scid.push_back(0U);
    long_scid.push_back(0U);
    const auto scid_result = test_support::parse_packet(long_scid, false);
    CHECK(!scid_result.ok());
    CHECK(scid_result.error == ParseError::InvalidScidLength);
}

void test_client_initial_minimum_datagram_size() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U, 0x03U});
    const ConnectionId scid = test_support::make_cid({0x04U});

    const std::vector<quic_gateway::Byte> tiny =
        test_support::build_initial(QuicVersion::Version1, dcid, scid, {},
                                    10U);
    CHECK(tiny.size() < quic_gateway::kMinimumClientInitialDatagramSize);
    const auto tiny_result = test_support::parse_packet(tiny, true);
    CHECK(!tiny_result.ok());
    CHECK(tiny_result.error == ParseError::DatagramTooShortForClientInitial);
    CHECK(tiny_result.packets.empty());
    CHECK(tiny_result.error_offset == 0U);

    const std::vector<quic_gateway::Byte> padded =
        test_support::build_initial(QuicVersion::Version1, dcid, scid, {},
                                    quic_gateway::kMinimumClientInitialDatagramSize);
    CHECK(padded.size() >= quic_gateway::kMinimumClientInitialDatagramSize);
    const auto padded_result = test_support::parse_packet(padded, true);
    CHECK(padded_result.ok());
    CHECK(padded_result.packets.size() == 1U);

    const std::vector<quic_gateway::Byte> exact =
        test_support::build_initial(QuicVersion::Version1, dcid, scid, {},
                                    1186U);
    CHECK(exact.size() == quic_gateway::kMinimumClientInitialDatagramSize);
    const auto exact_result = test_support::parse_packet(exact, true);
    CHECK(exact_result.ok());
    CHECK(exact_result.packets.size() == 1U);
}

void test_coalesced_long_packets() {
    const ConnectionId client_dcid = test_support::make_cid({0x11U, 0x22U});
    const ConnectionId server_scid = test_support::make_cid({0x33U, 0x44U});
    const ConnectionId final_dcid = test_support::make_cid({0x55U});

    const std::vector<quic_gateway::Byte> initial =
        test_support::build_initial(QuicVersion::Version1, client_dcid,
                                    server_scid, {0xaaU}, 30U);
    const std::vector<quic_gateway::Byte> handshake =
        test_support::build_long_packet(
            QuicVersion::Version1, PacketType::Handshake, server_scid,
            final_dcid, {}, 40U);
    const std::vector<quic_gateway::Byte> short_packet =
        test_support::build_short_packet(final_dcid, 9U);

    std::vector<quic_gateway::Byte> datagram = initial;
    datagram.insert(datagram.end(), handshake.begin(), handshake.end());
    datagram.insert(datagram.end(), short_packet.begin(), short_packet.end());

    quic_gateway::ParseOptions options;
    options.from_client = false;
    options.has_short_header_dcid_length = true;
    options.short_header_dcid_length = final_dcid.size();
    options.short_header_version = QuicVersion::Version1;
    const quic_gateway::ParseResult parsed = quic_gateway::parse_udp_datagram(
        ByteView(datagram.data(), datagram.size()), options);

    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 3U);
    if (parsed.ok() && parsed.packets.size() == 3U) {
        CHECK(parsed.packets[0].type == PacketType::Initial);
        CHECK(parsed.packets[0].packet_offset == 0U);
        CHECK(parsed.packets[0].payload_length == 30U);
        CHECK(parsed.packets[1].type == PacketType::Handshake);
        CHECK(parsed.packets[1].packet_offset == initial.size());
        CHECK(parsed.packets[1].payload_length == 40U);
        CHECK(parsed.packets[2].type == PacketType::ShortHeader);
        CHECK(parsed.packets[2].packet_offset ==
              initial.size() + handshake.size());
        CHECK(parsed.packets[2].dcid == final_dcid);
        CHECK(parsed.packets[2].payload_length == 9U);
    }
}

void test_short_header_requires_external_dcid_length() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U, 0x03U});
    const std::vector<quic_gateway::Byte> packet =
        test_support::build_short_packet(dcid, 5U);

    const auto missing = test_support::parse_packet(packet, false);
    CHECK(!missing.ok());
    CHECK(missing.error == ParseError::MissingShortHeaderDcidLength);

    quic_gateway::ParseOptions options;
    options.from_client = false;
    options.has_short_header_dcid_length = true;
    options.short_header_dcid_length = dcid.size();
    const auto parsed = quic_gateway::parse_udp_datagram(
        ByteView(packet.data(), packet.size()), options);
    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 1U);
    CHECK(parsed.packets[0].dcid == dcid);
    CHECK(parsed.packets[0].payload_length == 5U);

    std::vector<quic_gateway::Byte> bad_fixed = packet;
    bad_fixed[0] = static_cast<quic_gateway::Byte>(bad_fixed[0] & 0xbfU);
    const auto bad_fixed_result = quic_gateway::parse_udp_datagram(
        ByteView(bad_fixed.data(), bad_fixed.size()), options);
    CHECK(!bad_fixed_result.ok());
    CHECK(bad_fixed_result.error == ParseError::InvalidFixedBit);
}

void test_retry_packet_boundaries() {
    const ConnectionId dcid = test_support::make_cid({0x01U});
    const ConnectionId scid = test_support::make_cid({0x02U, 0x03U});
    const std::vector<quic_gateway::Byte> token{0x10U, 0x20U, 0x30U};
    const std::vector<quic_gateway::Byte> packet =
        test_support::build_long_packet(QuicVersion::Version1,
                                        PacketType::Retry, dcid, scid, token,
                                        0U);
    const auto parsed = test_support::parse_packet(packet, false);
    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 1U);
    if (parsed.ok() && parsed.packets.size() == 1U) {
        CHECK(parsed.packets[0].token.size() == token.size());
        CHECK(parsed.packets[0].retry_integrity_tag_offset ==
              packet.size() - 16U);
    }

    std::vector<quic_gateway::Byte> trailing = packet;
    trailing.push_back(0xffU);
    const auto trailing_result = test_support::parse_packet(trailing, false);
    CHECK(!trailing_result.ok());
    CHECK(trailing_result.error == ParseError::InvalidRetryFormat);
}

void test_version_negotiation_is_recognized_by_datagram_parser() {
    const ConnectionId dcid = test_support::make_cid({0x01U, 0x02U});
    const ConnectionId scid = test_support::make_cid({0x03U});
    const std::vector<std::uint32_t> versions{
        static_cast<std::uint32_t>(QuicVersion::Version2)};
    const std::vector<quic_gateway::Byte> packet =
        quic_gateway::make_version_negotiation(
            dcid, scid, versions, []() {
                return static_cast<quic_gateway::Byte>(0x00U);
            });
    const auto parsed = test_support::parse_packet(packet, false);
    CHECK(parsed.ok());
    CHECK(parsed.packets.size() == 1U);
    if (parsed.ok() && parsed.packets.size() == 1U) {
        CHECK(parsed.packets[0].type == PacketType::VersionNegotiation);
        CHECK(parsed.packets[0].offered_versions.size() == 1U);
        CHECK(parsed.packets[0].offered_versions[0] ==
              static_cast<std::uint32_t>(QuicVersion::Version2));
    }
}

void test_miscellaneous_malformed_inputs() {
    const auto empty = quic_gateway::parse_udp_datagram(ByteView{});
    CHECK(!empty.ok());
    CHECK(empty.error == ParseError::EmptyDatagram);

    const std::array<quic_gateway::Byte, 1> one_byte{{0xc0U}};
    const auto truncated = quic_gateway::parse_udp_datagram(
        ByteView(one_byte.data(), one_byte.size()));
    CHECK(!truncated.ok());
    CHECK(truncated.error == ParseError::Truncated);
}

}  // namespace

void run_parser_tests() {
    test_v1_packet_types();
    test_v2_packet_types_are_remapped();
    test_initial_token_and_payload_boundaries();
    test_lengths_and_fixed_bit_are_strict();
    test_connection_id_length_limits();
    test_client_initial_minimum_datagram_size();
    test_coalesced_long_packets();
    test_short_header_requires_external_dcid_length();
    test_retry_packet_boundaries();
    test_version_negotiation_is_recognized_by_datagram_parser();
    test_miscellaneous_malformed_inputs();
}
