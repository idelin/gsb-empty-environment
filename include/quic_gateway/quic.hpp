#ifndef QUIC_GATEWAY_QUIC_HPP
#define QUIC_GATEWAY_QUIC_HPP

#include "quic_gateway/common.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace quic_gateway {

enum class QuicVersion : std::uint32_t {
    Version1 = 0x00000001U,
    Version2 = 0x6b3343cfU,
    Negotiation = 0x00000000U
};

constexpr std::size_t kMinimumClientInitialDatagramSize = 1200;

enum class PacketType : std::uint8_t {
    Initial,
    ZeroRtt,
    Handshake,
    Retry,
    ShortHeader,
    VersionNegotiation
};

enum class VarintError {
    None,
    Truncated,
    NonMinimal
};

struct Varint {
    std::uint64_t value = 0;
    std::uint8_t encoded_length = 0;
};

struct VarintDecodeResult {
    Varint varint{};
    VarintError error = VarintError::None;

    bool ok() const noexcept { return error == VarintError::None; }
};

VarintDecodeResult decode_varint(ByteView bytes, std::size_t offset = 0,
                                 bool require_minimal = false) noexcept;
std::uint8_t varint_encoded_length(std::uint64_t value) noexcept;

struct PacketHeader {
    PacketType type = PacketType::Initial;
    bool long_header = false;
    bool fixed_bit = false;
    QuicVersion version = QuicVersion::Version1;

    ConnectionId dcid;
    ConnectionId scid;

    std::size_t packet_offset = 0;
    std::size_t packet_length = 0;
    std::size_t payload_offset = 0;
    std::size_t payload_length = 0;

    std::vector<Byte> token;
    std::size_t retry_integrity_tag_offset = 0;
    std::vector<std::uint32_t> offered_versions;
};

struct ParseOptions {
    bool from_client = true;
    bool enforce_client_initial_datagram_size = true;
    bool require_minimal_varints = true;

    bool has_short_header_dcid_length = false;
    std::size_t short_header_dcid_length = 0;
    QuicVersion short_header_version = QuicVersion::Version1;
};

enum class ParseError {
    None,
    EmptyDatagram,
    Truncated,
    InvalidFixedBit,
    InvalidDcidLength,
    InvalidScidLength,
    InvalidShortHeaderDcidLength,
    MissingShortHeaderDcidLength,
    TruncatedVarint,
    NonMinimalVarint,
    InvalidLength,
    InvalidTokenLength,
    InvalidRetryFormat,
    UnsupportedVersion,
    InvalidVersionNegotiation,
    DatagramTooShortForClientInitial,
    TrailingBytes
};

struct ParseResult {
    std::vector<PacketHeader> packets;
    ParseError error = ParseError::None;
    std::size_t error_offset = 0;

    bool ok() const noexcept { return error == ParseError::None; }
};

ParseResult parse_udp_datagram(ByteView datagram,
                               const ParseOptions& options = {});

const char* to_string(ParseError error) noexcept;
const char* to_string(PacketType type) noexcept;

}  // namespace quic_gateway

#endif
