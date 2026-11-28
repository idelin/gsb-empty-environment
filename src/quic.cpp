#include "quic_gateway/quic.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace quic_gateway {
namespace {

constexpr std::size_t kMaxConnectionIdLength = 20;
constexpr std::size_t kRetryIntegrityTagLength = 16;

std::uint32_t read_u32(ByteView bytes, std::size_t offset) noexcept {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3U]);
}

bool is_supported_version(std::uint32_t version) noexcept {
    return version == static_cast<std::uint32_t>(QuicVersion::Version1) ||
           version == static_cast<std::uint32_t>(QuicVersion::Version2);
}

bool range_available(ByteView bytes, std::size_t offset,
                     std::size_t length) noexcept {
    if (offset > bytes.size()) {
        return false;
    }
    return length <= bytes.size() - offset;
}

ParseError map_varint_error(VarintError error) noexcept {
    if (error == VarintError::Truncated) {
        return ParseError::TruncatedVarint;
    }
    if (error == VarintError::NonMinimal) {
        return ParseError::NonMinimalVarint;
    }
    return ParseError::None;
}

bool fail(ParseResult& result, ParseError error,
          std::size_t offset) noexcept {
    result.error = error;
    result.error_offset = offset;
    result.packets.clear();
    return false;
}

bool decode_required_varint(ByteView datagram, std::size_t offset,
                            bool require_minimal, Varint& output,
                            ParseError& error) noexcept {
    const VarintDecodeResult decoded =
        decode_varint(datagram, offset, require_minimal);
    if (!decoded.ok()) {
        error = map_varint_error(decoded.error);
        return false;
    }
    output = decoded.varint;
    return true;
}

PacketType v1_type(Byte first_byte) noexcept {
    const std::uint8_t type_bits =
        static_cast<std::uint8_t>((first_byte >> 4U) & 0x03U);
    switch (type_bits) {
        case 0:
            return PacketType::Initial;
        case 1:
            return PacketType::ZeroRtt;
        case 2:
            return PacketType::Handshake;
        default:
            return PacketType::Retry;
    }
}

PacketType v2_type(Byte first_byte) noexcept {
    const std::uint8_t type_bits =
        static_cast<std::uint8_t>((first_byte >> 4U) & 0x03U);
    switch (type_bits) {
        case 0:
            return PacketType::Retry;
        case 1:
            return PacketType::Initial;
        case 2:
            return PacketType::ZeroRtt;
        default:
            return PacketType::Handshake;
    }
}

bool parse_version_negotiation_packet(ByteView datagram, std::size_t start,
                                      PacketHeader& packet,
                                      ParseResult& result) noexcept {
    const Byte first_byte = datagram[start];
    if ((first_byte & 0x40U) != 0) {
        return fail(result, ParseError::InvalidVersionNegotiation, start);
    }
    if (!range_available(datagram, start, 6U)) {
        return fail(result, ParseError::Truncated, start);
    }

    const std::uint32_t version = read_u32(datagram, start + 1U);
    if (version != 0) {
        return fail(result, ParseError::InvalidVersionNegotiation, start + 1U);
    }

    std::size_t offset = start + 5U;
    const std::size_t dcid_length = datagram[offset];
    ++offset;
    if (dcid_length > kMaxConnectionIdLength) {
        return fail(result, ParseError::InvalidDcidLength, offset - 1U);
    }
    if (!range_available(datagram, offset, dcid_length)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const ByteView dcid_bytes = datagram.subspan(offset, dcid_length);
    const auto dcid = ConnectionId::from_bytes(dcid_bytes);
    if (!dcid.has_value()) {
        return fail(result, ParseError::InvalidDcidLength, offset);
    }
    offset += dcid_length;

    if (!range_available(datagram, offset, 1U)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const std::size_t scid_length = datagram[offset];
    ++offset;
    if (scid_length > kMaxConnectionIdLength) {
        return fail(result, ParseError::InvalidScidLength, offset - 1U);
    }
    if (!range_available(datagram, offset, scid_length)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const ByteView scid_bytes = datagram.subspan(offset, scid_length);
    const auto scid = ConnectionId::from_bytes(scid_bytes);
    if (!scid.has_value()) {
        return fail(result, ParseError::InvalidScidLength, offset);
    }
    offset += scid_length;

    if (datagram.size() - offset < 4U ||
        (datagram.size() - offset) % 4U != 0) {
        return fail(result, ParseError::InvalidVersionNegotiation, offset);
    }

    packet = PacketHeader{};
    packet.type = PacketType::VersionNegotiation;
    packet.long_header = true;
    packet.fixed_bit = false;
    packet.version = QuicVersion::Negotiation;
    packet.dcid = *dcid;
    packet.scid = *scid;
    packet.packet_offset = start;
    packet.packet_length = datagram.size() - start;
    packet.payload_offset = offset;
    packet.payload_length = datagram.size() - offset;

    while (offset < datagram.size()) {
        packet.offered_versions.push_back(read_u32(datagram, offset));
        offset += 4U;
    }

    result.packets.push_back(std::move(packet));
    return true;
}

bool parse_long_packet(ByteView datagram, std::size_t start,
                       const ParseOptions& options, PacketHeader& packet,
                       std::size_t& consumed, ParseResult& result) noexcept {
    if (!range_available(datagram, start, 6U)) {
        return fail(result, ParseError::Truncated, start);
    }

    const Byte first_byte = datagram[start];
    if ((first_byte & 0x40U) == 0) {
        return fail(result, ParseError::InvalidFixedBit, start);
    }

    const std::uint32_t version = read_u32(datagram, start + 1U);
    if (!is_supported_version(version)) {
        return fail(result, ParseError::UnsupportedVersion, start + 1U);
    }

    std::size_t offset = start + 5U;
    const std::size_t dcid_length = datagram[offset];
    ++offset;
    if (dcid_length > kMaxConnectionIdLength) {
        return fail(result, ParseError::InvalidDcidLength, offset - 1U);
    }
    if (!range_available(datagram, offset, dcid_length)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const ByteView dcid_bytes = datagram.subspan(offset, dcid_length);
    const auto dcid = ConnectionId::from_bytes(dcid_bytes);
    if (!dcid.has_value()) {
        return fail(result, ParseError::InvalidDcidLength, offset);
    }
    offset += dcid_length;

    if (!range_available(datagram, offset, 1U)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const std::size_t scid_length = datagram[offset];
    ++offset;
    if (scid_length > kMaxConnectionIdLength) {
        return fail(result, ParseError::InvalidScidLength, offset - 1U);
    }
    if (!range_available(datagram, offset, scid_length)) {
        return fail(result, ParseError::Truncated, offset);
    }
    const ByteView scid_bytes = datagram.subspan(offset, scid_length);
    const auto scid = ConnectionId::from_bytes(scid_bytes);
    if (!scid.has_value()) {
        return fail(result, ParseError::InvalidScidLength, offset);
    }
    offset += scid_length;

    const PacketType type =
        version == static_cast<std::uint32_t>(QuicVersion::Version1)
            ? v1_type(first_byte)
            : v2_type(first_byte);

    packet = PacketHeader{};
    packet.type = type;
    packet.long_header = true;
    packet.fixed_bit = true;
    packet.version = static_cast<QuicVersion>(version);
    packet.dcid = *dcid;
    packet.scid = *scid;
    packet.packet_offset = start;

    if (type == PacketType::Retry) {
        Varint token_length{};
        ParseError varint_error = ParseError::None;
        if (!decode_required_varint(datagram, offset,
                                    options.require_minimal_varints,
                                    token_length, varint_error)) {
            return fail(result, varint_error, offset);
        }
        offset += token_length.encoded_length;
        if (token_length.value > datagram.size() - offset) {
            return fail(result, ParseError::InvalidTokenLength, offset);
        }
        const std::size_t token_size =
            static_cast<std::size_t>(token_length.value);
        packet.token.assign(datagram.begin() + static_cast<std::ptrdiff_t>(offset),
                            datagram.begin() +
                                static_cast<std::ptrdiff_t>(offset + token_size));
        offset += token_size;

        if (datagram.size() - offset != kRetryIntegrityTagLength) {
            return fail(result, ParseError::InvalidRetryFormat, offset);
        }
        packet.retry_integrity_tag_offset = offset;
        packet.payload_offset = offset;
        packet.payload_length = kRetryIntegrityTagLength;
        packet.packet_length = datagram.size() - start;
        consumed = packet.packet_length;
        result.packets.push_back(std::move(packet));
        return true;
    }

    if (type == PacketType::Initial) {
        Varint token_length{};
        ParseError varint_error = ParseError::None;
        if (!decode_required_varint(datagram, offset,
                                    options.require_minimal_varints,
                                    token_length, varint_error)) {
            return fail(result, varint_error, offset);
        }
        offset += token_length.encoded_length;
        if (token_length.value > datagram.size() - offset) {
            return fail(result, ParseError::InvalidTokenLength, offset);
        }
        const std::size_t token_size =
            static_cast<std::size_t>(token_length.value);
        packet.token.assign(datagram.begin() + static_cast<std::ptrdiff_t>(offset),
                            datagram.begin() +
                                static_cast<std::ptrdiff_t>(offset + token_size));
        offset += token_size;
    }

    Varint payload_length{};
    ParseError varint_error = ParseError::None;
    if (!decode_required_varint(datagram, offset,
                                options.require_minimal_varints,
                                payload_length, varint_error)) {
        return fail(result, varint_error, offset);
    }
    offset += payload_length.encoded_length;
    if (payload_length.value > datagram.size() - offset) {
        return fail(result, ParseError::InvalidLength, offset);
    }
    if (payload_length.value == 0) {
        return fail(result, ParseError::InvalidLength, offset);
    }

    const std::size_t payload_size =
        static_cast<std::size_t>(payload_length.value);
    packet.payload_offset = offset;
    packet.payload_length = payload_size;
    packet.packet_length = (offset - start) + payload_size;
    consumed = packet.packet_length;
    result.packets.push_back(std::move(packet));
    return true;
}

bool parse_short_packet(ByteView datagram, std::size_t start,
                        const ParseOptions& options, PacketHeader& packet,
                        std::size_t& consumed, ParseResult& result) noexcept {
    if (!options.has_short_header_dcid_length) {
        return fail(result, ParseError::MissingShortHeaderDcidLength, start);
    }
    if (options.short_header_dcid_length > kMaxConnectionIdLength) {
        return fail(result, ParseError::InvalidShortHeaderDcidLength, start);
    }

    const Byte first_byte = datagram[start];
    if ((first_byte & 0x40U) == 0) {
        return fail(result, ParseError::InvalidFixedBit, start);
    }

    const std::size_t header_size = 1U + options.short_header_dcid_length;
    if (!range_available(datagram, start, header_size)) {
        return fail(result, ParseError::Truncated, start);
    }
    if (datagram.size() - start == header_size) {
        return fail(result, ParseError::InvalidLength, start + header_size);
    }

    const ByteView dcid_bytes =
        datagram.subspan(start + 1U, options.short_header_dcid_length);
    const auto dcid = ConnectionId::from_bytes(dcid_bytes);
    if (!dcid.has_value()) {
        return fail(result, ParseError::InvalidDcidLength,
                    start + 1U);
    }

    packet = PacketHeader{};
    packet.type = PacketType::ShortHeader;
    packet.long_header = false;
    packet.fixed_bit = true;
    packet.version = options.short_header_version;
    packet.dcid = *dcid;
    packet.packet_offset = start;
    packet.packet_length = datagram.size() - start;
    packet.payload_offset = start + header_size;
    packet.payload_length = datagram.size() - packet.payload_offset;
    consumed = packet.packet_length;
    result.packets.push_back(std::move(packet));
    return true;
}

}  // namespace

std::uint8_t varint_encoded_length(std::uint64_t value) noexcept {
    if (value < (1ULL << 6U)) {
        return 1;
    }
    if (value < (1ULL << 14U)) {
        return 2;
    }
    if (value < (1ULL << 30U)) {
        return 4;
    }
    return 8;
}

VarintDecodeResult decode_varint(ByteView bytes, std::size_t offset,
                                 bool require_minimal) noexcept {
    VarintDecodeResult result;
    if (offset >= bytes.size()) {
        result.error = VarintError::Truncated;
        return result;
    }

    const Byte prefix = bytes[offset];
    const std::uint8_t length_bits =
        static_cast<std::uint8_t>(prefix >> 6U);
    const std::uint8_t encoded_length =
        static_cast<std::uint8_t>(1U << length_bits);
    result.varint.encoded_length = encoded_length;

    if (!range_available(bytes, offset, encoded_length)) {
        result.error = VarintError::Truncated;
        return result;
    }

    std::uint64_t value = static_cast<std::uint64_t>(prefix & 0x3fU);
    for (std::size_t i = 1; i < encoded_length; ++i) {
        value = (value << 8U) |
                static_cast<std::uint64_t>(bytes[offset + i]);
    }
    result.varint.value = value;

    if (require_minimal &&
        encoded_length != varint_encoded_length(value)) {
        result.error = VarintError::NonMinimal;
    }
    return result;
}

ParseResult parse_udp_datagram(ByteView datagram,
                               const ParseOptions& options) {
    ParseResult result;
    if (datagram.empty()) {
        fail(result, ParseError::EmptyDatagram, 0);
        return result;
    }
    if (options.has_short_header_dcid_length &&
        options.short_header_dcid_length > kMaxConnectionIdLength) {
        fail(result, ParseError::InvalidShortHeaderDcidLength, 0);
        return result;
    }

    std::size_t offset = 0;
    while (offset < datagram.size()) {
        const Byte first_byte = datagram[offset];
        std::size_t consumed = 0;
        if ((first_byte & 0x80U) != 0) {
            if (offset + 5U <= datagram.size() &&
                read_u32(datagram, offset + 1U) == 0U) {
                if (offset != 0) {
                    fail(result, ParseError::InvalidVersionNegotiation, offset);
                    return result;
                }
                PacketHeader packet;
                if (!parse_version_negotiation_packet(datagram, offset,
                                                      packet, result)) {
                    return result;
                }
                consumed = packet.packet_length;
            } else {
                PacketHeader packet;
                if (!parse_long_packet(datagram, offset, options, packet,
                                       consumed, result)) {
                    return result;
                }
            }
        } else {
            PacketHeader packet;
            if (!parse_short_packet(datagram, offset, options, packet,
                                    consumed, result)) {
                return result;
            }
        }

        if (consumed == 0 || consumed > datagram.size() - offset) {
            fail(result, ParseError::InvalidLength, offset);
            return result;
        }
        offset += consumed;
    }

    if (options.from_client &&
        options.enforce_client_initial_datagram_size &&
        !result.packets.empty() &&
        result.packets.front().type == PacketType::Initial &&
        datagram.size() < kMinimumClientInitialDatagramSize) {
        fail(result, ParseError::DatagramTooShortForClientInitial, 0);
        return result;
    }

    return result;
}

const char* to_string(ParseError error) noexcept {
    switch (error) {
        case ParseError::None:
            return "none";
        case ParseError::EmptyDatagram:
            return "empty datagram";
        case ParseError::Truncated:
            return "truncated packet";
        case ParseError::InvalidFixedBit:
            return "invalid fixed bit";
        case ParseError::InvalidDcidLength:
            return "invalid DCID length";
        case ParseError::InvalidScidLength:
            return "invalid SCID length";
        case ParseError::InvalidShortHeaderDcidLength:
            return "invalid short-header DCID length";
        case ParseError::MissingShortHeaderDcidLength:
            return "missing short-header DCID length";
        case ParseError::TruncatedVarint:
            return "truncated variable-length integer";
        case ParseError::NonMinimalVarint:
            return "non-minimal variable-length integer";
        case ParseError::InvalidLength:
            return "invalid packet length";
        case ParseError::InvalidTokenLength:
            return "invalid token length";
        case ParseError::InvalidRetryFormat:
            return "invalid Retry packet format";
        case ParseError::UnsupportedVersion:
            return "unsupported QUIC version";
        case ParseError::InvalidVersionNegotiation:
            return "invalid Version Negotiation packet";
        case ParseError::DatagramTooShortForClientInitial:
            return "client Initial datagram is smaller than 1200 bytes";
        case ParseError::TrailingBytes:
            return "unexpected trailing bytes";
    }
    return "unknown parse error";
}

const char* to_string(PacketType type) noexcept {
    switch (type) {
        case PacketType::Initial:
            return "Initial";
        case PacketType::ZeroRtt:
            return "0-RTT";
        case PacketType::Handshake:
            return "Handshake";
        case PacketType::Retry:
            return "Retry";
        case PacketType::ShortHeader:
            return "Short Header";
        case PacketType::VersionNegotiation:
            return "Version Negotiation";
    }
    return "unknown packet type";
}

}  // namespace quic_gateway
