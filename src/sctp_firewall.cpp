#include "sctp_fw/sctp_firewall.h"

#include "sctp_fw/crc32c.h"
#include "sctp_fw/hmac_sha256.h"

#include <algorithm>
#include <array>
#include <iomanip>
#include <sstream>
#include <utility>

namespace sctp_fw {
namespace {

constexpr std::uint8_t kChunkData = 0;
constexpr std::uint8_t kChunkInit = 1;
constexpr std::uint8_t kChunkInitAck = 2;
constexpr std::uint8_t kChunkSack = 3;
constexpr std::uint8_t kChunkAbort = 6;
constexpr std::uint8_t kChunkShutdown = 7;
constexpr std::uint8_t kChunkCookieEcho = 10;
constexpr std::uint8_t kChunkCookieAck = 11;
constexpr std::uint8_t kChunkAuth = 15;
constexpr std::uint8_t kChunkAsconf = 0xC1;

constexpr std::uint16_t kParamStateCookie = 7;
constexpr std::uint16_t kParamIpv4Address = 5;
constexpr std::uint16_t kParamIpv6Address = 6;
constexpr std::uint16_t kParamAddIp = 0xC1;
constexpr std::uint16_t kParamDeleteIp = 0xC2;

constexpr std::size_t kCommonHeaderLength = 12;
constexpr std::size_t kInitFixedLength = 20;
constexpr std::size_t kMaxPacketLength = 8U * 1024U * 1024U;
constexpr std::uint32_t kMinimumReceiverWindow = 1500;

constexpr std::size_t kCookiePayloadLength = 60;
constexpr std::size_t kCookieMacLength = 32;
constexpr std::size_t kCookieLength = kCookiePayloadLength + kCookieMacLength;
constexpr std::size_t kCookieTimestampOffset = 8;
constexpr std::size_t kCookieSourcePortOffset = 16;
constexpr std::size_t kCookieDestinationPortOffset = 18;
constexpr std::size_t kCookieInitTagOffset = 20;
constexpr std::size_t kCookiePeerTagOffset = 24;
constexpr std::size_t kCookieSourceIpOffset = 28;
constexpr std::size_t kCookieDestinationIpOffset = 44;

std::uint16_t read_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(data[0]) << 8U) |
        static_cast<std::uint32_t>(data[1]));
}

std::uint32_t read_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_be64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(data[i]);
    }
    return value;
}

void write_be16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 8U);
    data[1] = static_cast<std::uint8_t>(value);
}

void write_be32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 24U);
    data[1] = static_cast<std::uint8_t>(value >> 16U);
    data[2] = static_cast<std::uint8_t>(value >> 8U);
    data[3] = static_cast<std::uint8_t>(value);
}

void write_be64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < 8; ++i) {
        data[7U - i] = static_cast<std::uint8_t>(value >> (i * 8U));
    }
}

std::size_t round_up_four(std::size_t value) noexcept {
    return (value + 3U) & ~static_cast<std::size_t>(3U);
}

bool is_unspecified(const IpAddress& address) noexcept {
    if (address.is_v4()) {
        return address.bytes[0] == 0U && address.bytes[1] == 0U &&
               address.bytes[2] == 0U && address.bytes[3] == 0U;
    }
    return std::all_of(address.bytes.begin(), address.bytes.end(),
                       [](std::uint8_t octet) { return octet == 0U; });
}

bool is_loopback(const IpAddress& address) noexcept {
    if (address.is_v4()) {
        return address.bytes[0] == 127U;
    }
    for (std::size_t i = 0; i < 15; ++i) {
        if (address.bytes[i] != 0U) {
            return false;
        }
    }
    return address.bytes[15] == 1U;
}

bool is_multicast(const IpAddress& address) noexcept {
    if (address.is_v4()) {
        return (address.bytes[0] & 0xF0U) == 0xE0U;
    }
    return address.bytes[0] == 0xFFU;
}

bool is_private_management(const IpAddress& address) noexcept {
    if (address.is_v4()) {
        const std::uint8_t a = address.bytes[0];
        const std::uint8_t b = address.bytes[1];
        if (a == 10U) {
            return true;
        }
        if (a == 172U && b >= 16U && b <= 31U) {
            return true;
        }
        if (a == 192U && b == 168U) {
            return true;
        }
        if (a == 169U && b == 254U) {
            return true;
        }
        if (a == 100U && b >= 64U && b <= 127U) {
            return true;
        }
        return false;
    }

    if ((address.bytes[0] & 0xFEU) == 0xFCU) {
        return true;  // fc00::/7 unique local address
    }
    return address.bytes[0] == 0xFEU &&
           (address.bytes[1] & 0xC0U) == 0x80U;  // fe80::/10 link local
}

bool is_authorized_address(const IpAddress& address,
                           const std::vector<IpAddress>& authorized) noexcept {
    return std::find(authorized.begin(), authorized.end(), address) != authorized.end();
}

ErrorCode validate_address_claims(const std::vector<AddressClaim>& claims,
                                  const IpAddress& actual_source,
                                  const std::vector<IpAddress>& authorized) noexcept {
    for (const AddressClaim& claim : claims) {
        if (is_unspecified(claim.address) || is_loopback(claim.address) ||
            is_multicast(claim.address)) {
            return ErrorCode::forbidden_multihoming_address;
        }
        if (is_private_management(claim.address) && claim.address != actual_source) {
            return ErrorCode::forbidden_multihoming_address;
        }
        if (claim.address == actual_source) {
            continue;
        }
        if (!is_authorized_address(claim.address, authorized)) {
            return ErrorCode::unauthorized_multihoming_address;
        }
    }
    return ErrorCode::none;
}

bool parse_decimal_octet(const std::string& text, std::uint8_t& value) noexcept {
    if (text.empty() || text.size() > 3U) {
        return false;
    }
    std::uint32_t parsed = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        parsed = parsed * 10U +
                 static_cast<std::uint32_t>(character - '0');
    }
    if (parsed > 255U) {
        return false;
    }
    value = static_cast<std::uint8_t>(parsed);
    return true;
}

bool parse_hex_group(const std::string& text, std::uint16_t& value) noexcept {
    if (text.empty() || text.size() > 4U) {
        return false;
    }
    std::uint16_t parsed = 0;
    for (const char character : text) {
        std::uint16_t digit = 0;
        if (character >= '0' && character <= '9') {
            digit = static_cast<std::uint16_t>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            digit = static_cast<std::uint16_t>(character - 'a' + 10);
        } else if (character >= 'A' && character <= 'F') {
            digit = static_cast<std::uint16_t>(character - 'A' + 10);
        } else {
            return false;
        }
        parsed = static_cast<std::uint16_t>(parsed * 16U + digit);
    }
    value = parsed;
    return true;
}

std::vector<std::string> split_groups(const std::string& text) {
    std::vector<std::string> groups;
    if (text.empty()) {
        return groups;
    }
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find(':', begin);
        groups.push_back(text.substr(begin, end == std::string::npos
                                                ? std::string::npos
                                                : end - begin));
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1U;
    }
    return groups;
}

IpAddress read_ipv4_parameter(const std::uint8_t* bytes, std::size_t offset) noexcept {
    return IpAddress::ipv4(bytes[offset], bytes[offset + 1U],
                           bytes[offset + 2U], bytes[offset + 3U]);
}

IpAddress read_ipv6_parameter(const std::uint8_t* bytes,
                              std::size_t offset) noexcept {
    std::array<std::uint8_t, 16> address{};
    for (std::size_t i = 0; i < 16; ++i) {
        address[i] = bytes[offset + i];
    }
    return IpAddress::ipv6(address);
}

ErrorCode parse_parameter_list(const std::uint8_t* data, std::size_t begin,
                               std::size_t end, bool asconf,
                               std::vector<Parameter>& output,
                               std::vector<AddressClaim>* claims) {
    std::size_t offset = begin;
    while (offset < end) {
        if (end - offset < 4U) {
            return ErrorCode::malformed_parameter;
        }
        const std::uint16_t type = read_be16(data + offset);
        const std::uint16_t length = read_be16(data + offset + 2U);
        if (length < 4U) {
            return ErrorCode::malformed_parameter;
        }
        const std::size_t length_size = static_cast<std::size_t>(length);
        if (offset + length_size > end) {
            return ErrorCode::malformed_parameter;
        }
        const std::size_t padded_length = round_up_four(length_size);
        if (offset + padded_length > end) {
            return ErrorCode::malformed_parameter;
        }

        Parameter parameter;
        parameter.type = type;
        parameter.length = length;
        parameter.offset = offset;

        if (type == kParamIpv4Address || type == kParamIpv6Address) {
            const std::size_t expected = type == kParamIpv4Address ? 8U : 20U;
            if (length_size != expected) {
                return ErrorCode::malformed_parameter;
            }
            if (claims != nullptr) {
                AddressClaim claim;
                claim.offset = offset;
                claim.address = type == kParamIpv4Address
                                    ? read_ipv4_parameter(data, offset + 4U)
                                    : read_ipv6_parameter(data, offset + 4U);
                claims->push_back(claim);
            }
        } else if (asconf && (type == kParamAddIp || type == kParamDeleteIp)) {
            if (length_size < 8U) {
                return ErrorCode::malformed_parameter;
            }
            const ErrorCode nested_error =
                parse_parameter_list(data, offset + 4U, offset + length_size,
                                     false, parameter.nested, claims);
            if (nested_error != ErrorCode::none) {
                return nested_error;
            }
            if (parameter.nested.empty()) {
                return ErrorCode::malformed_parameter;
            }
        }

        output.push_back(std::move(parameter));
        offset += padded_length;
    }
    return offset == end ? ErrorCode::none : ErrorCode::malformed_parameter;
}

ErrorCode parse_chunk_parameters(const std::uint8_t* data, SctpChunk& chunk) {
    const std::size_t chunk_end = chunk.offset + static_cast<std::size_t>(chunk.length);
    if (chunk.type == kChunkInit || chunk.type == kChunkInitAck) {
        if (static_cast<std::size_t>(chunk.length) < kInitFixedLength) {
            return ErrorCode::malformed_init;
        }
        return parse_parameter_list(data, chunk.offset + kInitFixedLength,
                                    chunk_end, false, chunk.parameters,
                                    &chunk.address_claims);
    }
    if (chunk.type == kChunkAsconf) {
        if (static_cast<std::size_t>(chunk.length) < 8U) {
            return ErrorCode::malformed_parameter;
        }
        return parse_parameter_list(data, chunk.offset + 8U, chunk_end, true,
                                    chunk.parameters, &chunk.address_claims);
    }
    return ErrorCode::none;
}

struct InitFields {
    std::uint32_t initiate_tag = 0;
    std::uint32_t receiver_window = 0;
    std::uint16_t outbound_streams = 0;
    std::uint16_t inbound_streams = 0;
    std::uint32_t initial_tsn = 0;
};

bool parse_init_fields(const std::uint8_t* data, const SctpChunk& chunk,
                       InitFields& fields) noexcept {
    if (static_cast<std::size_t>(chunk.length) < kInitFixedLength) {
        return false;
    }
    const std::size_t base = chunk.offset + 4U;
    fields.initiate_tag = read_be32(data + base);
    fields.receiver_window = read_be32(data + base + 4U);
    fields.outbound_streams = read_be16(data + base + 8U);
    fields.inbound_streams = read_be16(data + base + 10U);
    fields.initial_tsn = read_be32(data + base + 12U);
    return true;
}

ErrorCode validate_init_parameters(const InitFields& fields) noexcept {
    if (fields.initiate_tag == 0U) {
        return ErrorCode::init_zero_tag;
    }
    if (fields.receiver_window < kMinimumReceiverWindow) {
        return ErrorCode::init_window_too_small;
    }
    if (fields.outbound_streams == 0U || fields.inbound_streams == 0U) {
        return ErrorCode::init_zero_streams;
    }
    return ErrorCode::none;
}

struct CookieData {
    std::uint64_t timestamp = 0;
    std::uint16_t source_port = 0;
    std::uint16_t destination_port = 0;
    std::uint32_t init_tag = 0;
    std::uint32_t peer_tag = 0;
    IpAddress source_ip;
    IpAddress destination_ip;
};

std::vector<std::uint8_t> encode_cookie(FirewallConfig const& config,
                                        const CookieData& cookie) {
    std::vector<std::uint8_t> payload(kCookiePayloadLength, 0);
    payload[0] = 'S';
    payload[1] = 'F';
    payload[2] = 'C';
    payload[3] = '1';
    payload[4] = 1U;
    payload[5] = static_cast<std::uint8_t>(cookie.source_ip.version);
    write_be64(payload.data() + kCookieTimestampOffset, cookie.timestamp);
    write_be16(payload.data() + kCookieSourcePortOffset, cookie.source_port);
    write_be16(payload.data() + kCookieDestinationPortOffset,
               cookie.destination_port);
    write_be32(payload.data() + kCookieInitTagOffset, cookie.init_tag);
    write_be32(payload.data() + kCookiePeerTagOffset, cookie.peer_tag);
    for (std::size_t i = 0; i < 16; ++i) {
        payload[kCookieSourceIpOffset + i] = cookie.source_ip.bytes[i];
        payload[kCookieDestinationIpOffset + i] = cookie.destination_ip.bytes[i];
    }

    const Sha256Digest mac =
        hmac_sha256(config.cookie_key.data(), config.cookie_key.size(),
                    payload.data(), payload.size());
    std::vector<std::uint8_t> cookie_bytes = payload;
    cookie_bytes.insert(cookie_bytes.end(), mac.begin(), mac.end());
    return cookie_bytes;
}

ErrorCode decode_cookie(FirewallConfig const& config,
                        const std::vector<std::uint8_t>& cookie_bytes,
                        CookieData& cookie) noexcept {
    if (cookie_bytes.size() != kCookieLength || config.cookie_key.size() < 16U) {
        return cookie_bytes.size() == kCookieLength
                   ? ErrorCode::invalid_configuration
                   : ErrorCode::malformed_cookie;
    }
    const Sha256Digest expected =
        hmac_sha256(config.cookie_key.data(), config.cookie_key.size(),
                    cookie_bytes.data(), kCookiePayloadLength);
    if (!constant_time_equal(cookie_bytes.data() + kCookiePayloadLength,
                             expected.data(), expected.size())) {
        return ErrorCode::cookie_bad_mac;
    }
    if (cookie_bytes[0] != 'S' || cookie_bytes[1] != 'F' ||
        cookie_bytes[2] != 'C' || cookie_bytes[3] != '1' ||
        cookie_bytes[4] != 1U) {
        return ErrorCode::malformed_cookie;
    }
    const std::uint8_t family = cookie_bytes[5];
    if (family != static_cast<std::uint8_t>(IpVersion::v4) &&
        family != static_cast<std::uint8_t>(IpVersion::v6)) {
        return ErrorCode::malformed_cookie;
    }
    if (family == static_cast<std::uint8_t>(IpVersion::v4)) {
        for (std::size_t i = 0; i < 12; ++i) {
            if (cookie_bytes[kCookieSourceIpOffset + 4U + i] != 0U ||
                cookie_bytes[kCookieDestinationIpOffset + 4U + i] != 0U) {
                return ErrorCode::malformed_cookie;
            }
        }
    }

    cookie.timestamp = read_be64(cookie_bytes.data() + kCookieTimestampOffset);
    cookie.source_port =
        read_be16(cookie_bytes.data() + kCookieSourcePortOffset);
    cookie.destination_port =
        read_be16(cookie_bytes.data() + kCookieDestinationPortOffset);
    cookie.init_tag = read_be32(cookie_bytes.data() + kCookieInitTagOffset);
    cookie.peer_tag = read_be32(cookie_bytes.data() + kCookiePeerTagOffset);

    std::array<std::uint8_t, 16> source{};
    std::array<std::uint8_t, 16> destination{};
    for (std::size_t i = 0; i < 16; ++i) {
        source[i] = cookie_bytes[kCookieSourceIpOffset + i];
        destination[i] = cookie_bytes[kCookieDestinationIpOffset + i];
    }
    cookie.source_ip = family == static_cast<std::uint8_t>(IpVersion::v4)
                           ? IpAddress::ipv4(source[0], source[1], source[2], source[3])
                           : IpAddress::ipv6(source);
    cookie.destination_ip =
        family == static_cast<std::uint8_t>(IpVersion::v4)
            ? IpAddress::ipv4(destination[0], destination[1],
                              destination[2], destination[3])
            : IpAddress::ipv6(destination);
    return ErrorCode::none;
}

ErrorCode check_cookie_time(FirewallConfig const& config,
                            const CookieData& cookie,
                            std::uint64_t now_epoch_seconds) noexcept {
    if (now_epoch_seconds < cookie.timestamp) {
        return ErrorCode::cookie_future_timestamp;
    }
    const std::uint64_t age = now_epoch_seconds - cookie.timestamp;
    if (config.cookie_lifetime_seconds == 0U ||
        age > config.cookie_lifetime_seconds) {
        return ErrorCode::cookie_expired;
    }
    return ErrorCode::none;
}

bool cookie_binding_inbound_matches(const CookieData& cookie,
                                    const ParseResult& parsed,
                                    const PacketContext& context) noexcept {
    return cookie.source_ip == context.source_ip &&
           cookie.destination_ip == context.destination_ip &&
           cookie.source_port == parsed.header.source_port &&
           cookie.destination_port == parsed.header.destination_port &&
           cookie.peer_tag == parsed.header.verification_tag;
}

bool cookie_binding_outbound_matches(const CookieData& cookie,
                                     const ParseResult& parsed,
                                     const PacketContext& context) noexcept {
    return cookie.source_ip == context.destination_ip &&
           cookie.destination_ip == context.source_ip &&
           cookie.source_port == parsed.header.destination_port &&
           cookie.destination_port == parsed.header.source_port &&
           cookie.init_tag == parsed.header.verification_tag;
}

std::uint32_t derive_tag(FirewallConfig const& config,
                         std::uint8_t domain,
                         const PacketContext& context,
                         std::uint16_t source_port,
                         std::uint16_t destination_port,
                         std::uint32_t peer_init_tag,
                         std::uint64_t now_epoch_seconds) {
    std::vector<std::uint8_t> material;
    material.reserve(48);
    material.push_back(domain);
    material.push_back(static_cast<std::uint8_t>(context.source_ip.version));
    for (std::size_t i = 0; i < 16; ++i) {
        material.push_back(context.source_ip.bytes[i]);
    }
    for (std::size_t i = 0; i < 16; ++i) {
        material.push_back(context.destination_ip.bytes[i]);
    }
    material.push_back(static_cast<std::uint8_t>(source_port >> 8U));
    material.push_back(static_cast<std::uint8_t>(source_port));
    material.push_back(static_cast<std::uint8_t>(destination_port >> 8U));
    material.push_back(static_cast<std::uint8_t>(destination_port));
    material.push_back(static_cast<std::uint8_t>(peer_init_tag >> 24U));
    material.push_back(static_cast<std::uint8_t>(peer_init_tag >> 16U));
    material.push_back(static_cast<std::uint8_t>(peer_init_tag >> 8U));
    material.push_back(static_cast<std::uint8_t>(peer_init_tag));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 56U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 48U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 40U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 32U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 24U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 16U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds >> 8U));
    material.push_back(static_cast<std::uint8_t>(now_epoch_seconds));

    const Sha256Digest digest =
        hmac_sha256(config.cookie_key.data(), config.cookie_key.size(),
                    material.data(), material.size());
    const std::uint32_t value = read_be32(digest.data());
    return value == 0U ? 1U : value;
}

bool append_chunk(std::vector<std::uint8_t>& packet,
                  std::uint8_t type,
                  std::uint8_t flags,
                  const std::vector<std::uint8_t>& value) {
    if (value.size() + 4U > 65535U) {
        return false;
    }
    packet.push_back(type);
    packet.push_back(flags);
    const std::uint16_t length =
        static_cast<std::uint16_t>(value.size() + 4U);
    packet.push_back(static_cast<std::uint8_t>(length >> 8U));
    packet.push_back(static_cast<std::uint8_t>(length));
    packet.insert(packet.end(), value.begin(), value.end());
    while (packet.size() % 4U != 0U) {
        packet.push_back(0U);
    }
    return true;
}

void append_parameter(std::vector<std::uint8_t>& destination,
                      std::uint16_t type,
                      const std::vector<std::uint8_t>& value) {
    const std::uint16_t length =
        static_cast<std::uint16_t>(value.size() + 4U);
    destination.push_back(static_cast<std::uint8_t>(type >> 8U));
    destination.push_back(static_cast<std::uint8_t>(type));
    destination.push_back(static_cast<std::uint8_t>(length >> 8U));
    destination.push_back(static_cast<std::uint8_t>(length));
    destination.insert(destination.end(), value.begin(), value.end());
    while (destination.size() % 4U != 0U) {
        destination.push_back(0U);
    }
}

void set_checksum(std::vector<std::uint8_t>& packet) {
    packet[8] = 0U;
    packet[9] = 0U;
    packet[10] = 0U;
    packet[11] = 0U;
    const std::uint32_t checksum =
        sctp_checksum(packet.data(), packet.size());
    write_be32(packet.data() + 8U, checksum);
}

ErrorCode validate_init_packet(const std::uint8_t* data,
                               const ParseResult& parsed,
                               InitFields& fields) {
    if (parsed.packet.chunks.size() != 1U ||
        parsed.packet.chunks[0].type != kChunkInit) {
        return ErrorCode::init_not_alone;
    }
    if (parsed.packet.header.verification_tag != 0U) {
        return ErrorCode::init_verification_tag_nonzero;
    }
    if (!parse_init_fields(data, parsed.packet.chunks[0], fields)) {
        return ErrorCode::malformed_init;
    }
    return validate_init_parameters(fields);
}

AssociationKey inbound_key(const ParseResult& parsed,
                           const PacketContext& context) noexcept {
    AssociationKey key;
    key.peer_ip = context.source_ip;
    key.local_ip = context.destination_ip;
    key.peer_port = parsed.header.source_port;
    key.local_port = parsed.header.destination_port;
    return key;
}

AssociationKey outbound_key(const ParseResult& parsed,
                            const PacketContext& context) noexcept {
    AssociationKey key;
    key.peer_ip = context.destination_ip;
    key.local_ip = context.source_ip;
    key.peer_port = parsed.header.destination_port;
    key.local_port = parsed.header.source_port;
    return key;
}

std::vector<const SctpChunk*> find_auth_chunks(const ParsedSctpPacket& packet) {
    std::vector<const SctpChunk*> auth_chunks;
    for (const SctpChunk& chunk : packet.chunks) {
        if (chunk.type == kChunkAuth) {
            auth_chunks.push_back(&chunk);
        }
    }
    return auth_chunks;
}

ErrorCode verify_auth(const std::uint8_t* data, std::size_t length,
                      const ParsedSctpPacket& parsed,
                      const FirewallConfig& config) {
    const std::vector<const SctpChunk*> auth_chunks = find_auth_chunks(parsed);
    if (auth_chunks.size() > 1U) {
        return ErrorCode::duplicate_auth_chunk;
    }
    if (auth_chunks.empty()) {
        return ErrorCode::unauthenticated_asconf;
    }
    if (config.sctp_auth_key.empty()) {
        return ErrorCode::invalid_configuration;
    }
    const SctpChunk& auth = *auth_chunks[0];
    if (auth.length != 40U) {
        return ErrorCode::invalid_sctp_auth;
    }
    if (read_be16(data + auth.value_offset) != config.sctp_auth_key_id ||
        read_be16(data + auth.value_offset + 2U) != 2U) {
        return ErrorCode::invalid_sctp_auth;
    }

    std::vector<std::uint8_t> authenticated_copy(data, data + length);
    authenticated_copy[8] = 0U;
    authenticated_copy[9] = 0U;
    authenticated_copy[10] = 0U;
    authenticated_copy[11] = 0U;
    for (std::size_t i = 0; i < 32U; ++i) {
        authenticated_copy[auth.value_offset + 4U + i] = 0U;
    }
    const Sha256Digest digest =
        hmac_sha256(config.sctp_auth_key.data(), config.sctp_auth_key.size(),
                    authenticated_copy.data(), authenticated_copy.size());
    if (!constant_time_equal(data + auth.value_offset + 4U, digest.data(),
                             digest.size())) {
        return ErrorCode::invalid_sctp_auth;
    }
    return ErrorCode::none;
}

ErrorCode validate_generic_chunks(const std::uint8_t* data, std::size_t length,
                                  const ParseResult& parsed,
                                  const PacketContext& context,
                                  const FirewallConfig& config,
                                  const std::vector<IpAddress>& authorized,
                                  std::uint32_t expected_tag) {
    if (parsed.packet.header.verification_tag != expected_tag) {
        return ErrorCode::verification_tag_mismatch;
    }

    const std::vector<const SctpChunk*> auth_chunks =
        find_auth_chunks(parsed.packet);
    if (!auth_chunks.empty()) {
        const ErrorCode auth_error =
            verify_auth(data, length, parsed.packet, config);
        if (auth_error != ErrorCode::none) {
            return auth_error;
        }
    }

    const bool has_asconf =
        std::any_of(parsed.packet.chunks.begin(), parsed.packet.chunks.end(),
                    [](const SctpChunk& chunk) {
                        return chunk.type == kChunkAsconf;
                    });
    if (has_asconf) {
        if (auth_chunks.empty()) {
            return ErrorCode::unauthenticated_asconf;
        }
        for (const SctpChunk& chunk : parsed.packet.chunks) {
            if (chunk.type != kChunkAsconf) {
                continue;
            }
            const ErrorCode address_error =
                validate_address_claims(chunk.address_claims, context.source_ip,
                                        authorized);
            if (address_error != ErrorCode::none) {
                return address_error;
            }
        }
    }

    for (const SctpChunk& chunk : parsed.packet.chunks) {
        if (chunk.type == kChunkInit || chunk.type == kChunkInitAck ||
            chunk.type == kChunkCookieEcho || chunk.type == kChunkCookieAck) {
            return ErrorCode::unexpected_chunk;
        }
    }
    return ErrorCode::none;
}

InspectionResult make_rejection(ErrorCode error, std::size_t chunk_index = 0) {
    InspectionResult result;
    result.error = error;
    result.chunk_index = chunk_index;
    return result;
}

InspectionResult make_acceptance(std::size_t chunk_index = 0) {
    InspectionResult result;
    result.accepted = true;
    result.chunk_index = chunk_index;
    return result;
}

}  // namespace

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::none:
            return "ok";
        case ErrorCode::invalid_argument:
            return "invalid argument";
        case ErrorCode::invalid_configuration:
            return "invalid configuration";
        case ErrorCode::packet_too_short:
            return "packet too short";
        case ErrorCode::packet_too_large:
            return "packet too large";
        case ErrorCode::checksum_mismatch:
            return "SCTP CRC32C mismatch";
        case ErrorCode::chunk_header_truncated:
            return "truncated chunk header";
        case ErrorCode::chunk_length_too_small:
            return "chunk length below 4";
        case ErrorCode::chunk_length_beyond_packet:
            return "chunk length beyond packet";
        case ErrorCode::missing_chunk_padding:
            return "missing 4-byte chunk padding";
        case ErrorCode::malformed_parameter:
            return "malformed chunk parameter";
        case ErrorCode::malformed_init:
            return "malformed INIT";
        case ErrorCode::init_not_alone:
            return "INIT is not the sole chunk";
        case ErrorCode::init_verification_tag_nonzero:
            return "INIT verification tag is nonzero";
        case ErrorCode::init_zero_tag:
            return "INIT initiate tag is zero";
        case ErrorCode::init_window_too_small:
            return "INIT receiver window below 1500";
        case ErrorCode::init_zero_streams:
            return "INIT stream count is zero";
        case ErrorCode::init_ack_malformed:
            return "malformed INIT ACK";
        case ErrorCode::malformed_cookie:
            return "malformed state cookie";
        case ErrorCode::cookie_bad_mac:
            return "state cookie HMAC mismatch";
        case ErrorCode::cookie_expired:
            return "state cookie expired";
        case ErrorCode::cookie_future_timestamp:
            return "state cookie timestamp is in the future";
        case ErrorCode::cookie_binding_mismatch:
            return "state cookie binding mismatch";
        case ErrorCode::cookie_verification_tag_mismatch:
            return "state cookie verification tag mismatch";
        case ErrorCode::forbidden_multihoming_address:
            return "forbidden multihoming address";
        case ErrorCode::unauthorized_multihoming_address:
            return "unauthorized multihoming address";
        case ErrorCode::unauthenticated_asconf:
            return "ASCONF lacks SCTP-AUTH";
        case ErrorCode::invalid_sctp_auth:
            return "invalid SCTP-AUTH HMAC";
        case ErrorCode::association_not_found:
            return "association not found";
        case ErrorCode::verification_tag_mismatch:
            return "verification tag mismatch";
        case ErrorCode::unexpected_chunk:
            return "unexpected SCTP chunk";
        case ErrorCode::duplicate_auth_chunk:
            return "duplicate SCTP-AUTH chunk";
    }
    return "unknown error";
}

IpAddress IpAddress::ipv4(std::uint8_t a, std::uint8_t b,
                          std::uint8_t c, std::uint8_t d) noexcept {
    IpAddress address;
    address.version = IpVersion::v4;
    address.bytes[0] = a;
    address.bytes[1] = b;
    address.bytes[2] = c;
    address.bytes[3] = d;
    return address;
}

IpAddress IpAddress::ipv6(
    const std::array<std::uint8_t, 16>& bytes) noexcept {
    IpAddress address;
    address.version = IpVersion::v6;
    address.bytes = bytes;
    return address;
}

std::optional<IpAddress> IpAddress::parse(const std::string& text) noexcept {
    const std::size_t first_colon = text.find(':');
    if (first_colon == std::string::npos) {
        std::vector<std::string> parts;
        std::size_t begin = 0;
        while (begin <= text.size()) {
            const std::size_t end = text.find('.', begin);
            parts.push_back(text.substr(begin, end == std::string::npos
                                                   ? std::string::npos
                                                   : end - begin));
            if (end == std::string::npos) {
                break;
            }
            begin = end + 1U;
        }
        if (parts.size() != 4U) {
            return std::nullopt;
        }
        std::array<std::uint8_t, 4> octets{};
        for (std::size_t i = 0; i < 4U; ++i) {
            if (!parse_decimal_octet(parts[i], octets[i])) {
                return std::nullopt;
            }
        }
        return ipv4(octets[0], octets[1], octets[2], octets[3]);
    }

    const std::size_t compression = text.find("::");
    if (compression != std::string::npos &&
        text.rfind("::") != compression) {
        return std::nullopt;
    }

    std::vector<std::uint16_t> groups;
    if (compression == std::string::npos) {
        const std::vector<std::string> texts = split_groups(text);
        if (texts.size() != 8U) {
            return std::nullopt;
        }
        for (const std::string& group : texts) {
            std::uint16_t value = 0;
            if (!parse_hex_group(group, value)) {
                return std::nullopt;
            }
            groups.push_back(value);
        }
    } else {
        const std::vector<std::string> left =
            split_groups(text.substr(0U, compression));
        const std::vector<std::string> right =
            split_groups(text.substr(compression + 2U));
        if (left.size() + right.size() > 7U) {
            return std::nullopt;
        }
        for (const std::string& group : left) {
            std::uint16_t value = 0;
            if (!parse_hex_group(group, value)) {
                return std::nullopt;
            }
            groups.push_back(value);
        }
        const std::size_t zeros = 8U - left.size() - right.size();
        groups.insert(groups.end(), zeros, 0U);
        for (const std::string& group : right) {
            std::uint16_t value = 0;
            if (!parse_hex_group(group, value)) {
                return std::nullopt;
            }
            groups.push_back(value);
        }
    }
    if (groups.size() != 8U) {
        return std::nullopt;
    }

    std::array<std::uint8_t, 16> bytes{};
    for (std::size_t i = 0; i < 8U; ++i) {
        bytes[i * 2U] = static_cast<std::uint8_t>(groups[i] >> 8U);
        bytes[i * 2U + 1U] = static_cast<std::uint8_t>(groups[i]);
    }
    return ipv6(bytes);
}

std::string IpAddress::to_string() const {
    if (is_v4()) {
        return std::to_string(static_cast<unsigned>(bytes[0])) + "." +
               std::to_string(static_cast<unsigned>(bytes[1])) + "." +
               std::to_string(static_cast<unsigned>(bytes[2])) + "." +
               std::to_string(static_cast<unsigned>(bytes[3]));
    }
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < 8U; ++i) {
        if (i != 0U) {
            stream << ':';
        }
        stream << std::setw(4)
               << static_cast<unsigned>(read_be16(bytes.data() + i * 2U));
    }
    return stream.str();
}

bool operator==(const IpAddress& left, const IpAddress& right) noexcept {
    return left.version == right.version && left.bytes == right.bytes;
}

bool operator!=(const IpAddress& left, const IpAddress& right) noexcept {
    return !(left == right);
}

bool operator<(const IpAddress& left, const IpAddress& right) noexcept {
    if (left.version != right.version) {
        return static_cast<std::uint8_t>(left.version) <
               static_cast<std::uint8_t>(right.version);
    }
    return std::lexicographical_compare(left.bytes.begin(), left.bytes.end(),
                                        right.bytes.begin(), right.bytes.end());
}

ParseResult parse_sctp_packet(const std::uint8_t* data, std::size_t length,
                              bool verify_checksum) {
    ParseResult result;
    if (data == nullptr) {
        result.error = ErrorCode::invalid_argument;
        return result;
    }
    if (length < kCommonHeaderLength) {
        result.error = ErrorCode::packet_too_short;
        return result;
    }
    if (length > kMaxPacketLength) {
        result.error = ErrorCode::packet_too_large;
        return result;
    }

    result.packet.header.source_port = read_be16(data);
    result.packet.header.destination_port = read_be16(data + 2U);
    result.packet.header.verification_tag = read_be32(data + 4U);
    result.packet.header.checksum = read_be32(data + 8U);

    const std::uint32_t computed_checksum = sctp_checksum(data, length);
    result.checksum_valid = computed_checksum == result.packet.header.checksum;
    if (verify_checksum && !result.checksum_valid) {
        result.error = ErrorCode::checksum_mismatch;
        result.error_offset = 8U;
        return result;
    }

    std::size_t offset = kCommonHeaderLength;
    while (offset < length) {
        if (length - offset < 4U) {
            result.error = ErrorCode::chunk_header_truncated;
            result.error_offset = offset;
            return result;
        }
        const std::uint8_t type = data[offset];
        const std::uint8_t flags = data[offset + 1U];
        const std::uint16_t chunk_length = read_be16(data + offset + 2U);
        if (chunk_length < 4U) {
            result.error = ErrorCode::chunk_length_too_small;
            result.error_offset = offset;
            return result;
        }
        const std::size_t length_size = static_cast<std::size_t>(chunk_length);
        if (offset + length_size > length) {
            result.error = ErrorCode::chunk_length_beyond_packet;
            result.error_offset = offset;
            return result;
        }
        const std::size_t padded_length = round_up_four(length_size);
        if (offset + padded_length > length) {
            result.error = ErrorCode::missing_chunk_padding;
            result.error_offset = offset;
            return result;
        }

        SctpChunk chunk;
        chunk.type = type;
        chunk.flags = flags;
        chunk.length = chunk_length;
        chunk.offset = offset;
        chunk.value_offset = offset + 4U;
        chunk.value_length = length_size - 4U;
        result.packet.chunks.push_back(std::move(chunk));

        const ErrorCode parameter_error =
            parse_chunk_parameters(data, result.packet.chunks.back());
        if (parameter_error != ErrorCode::none) {
            result.error = parameter_error;
            result.error_offset = offset;
            return result;
        }
        offset += padded_length;
    }

    if (offset != length) {
        result.error = ErrorCode::chunk_header_truncated;
        result.error_offset = offset;
    }
    return result;
}

ParseResult parse_sctp_packet(const std::vector<std::uint8_t>& packet,
                              bool verify_checksum) {
    return parse_sctp_packet(packet.data(), packet.size(), verify_checksum);
}

SctpFirewall::SctpFirewall(FirewallConfig config)
    : config_(std::move(config)) {}

InspectionResult SctpFirewall::inspect_inbound(
    const std::uint8_t* data, std::size_t length,
    const PacketContext& context, std::uint64_t now_epoch_seconds) const {
    return inspect(data, length, context, true, now_epoch_seconds);
}

InspectionResult SctpFirewall::inspect_inbound(
    const std::vector<std::uint8_t>& packet, const PacketContext& context,
    std::uint64_t now_epoch_seconds) const {
    return inspect_inbound(packet.data(), packet.size(), context,
                           now_epoch_seconds);
}

InspectionResult SctpFirewall::inspect_outbound(
    const std::uint8_t* data, std::size_t length,
    const PacketContext& context, std::uint64_t now_epoch_seconds) const {
    return inspect(data, length, context, false, now_epoch_seconds);
}

InspectionResult SctpFirewall::inspect_outbound(
    const std::vector<std::uint8_t>& packet, const PacketContext& context,
    std::uint64_t now_epoch_seconds) const {
    return inspect_outbound(packet.data(), packet.size(), context,
                            now_epoch_seconds);
}

InspectionResult SctpFirewall::inspect(
    const std::uint8_t* data, std::size_t length,
    const PacketContext& context, bool inbound,
    std::uint64_t now_epoch_seconds) const {
    const ParseResult parsed = parse_sctp_packet(data, length, true);
    if (!parsed.ok()) {
        return make_rejection(parsed.error, parsed.error_offset);
    }
    if (parsed.packet.chunks.empty()) {
        return make_rejection(ErrorCode::unexpected_chunk);
    }

    const SctpChunk& first = parsed.packet.chunks[0];
    if (inbound) {
        if (first.type == kChunkInit) {
            InitFields fields;
            const ErrorCode init_error =
                validate_init_packet(data, parsed, fields);
            if (init_error != ErrorCode::none) {
                return make_rejection(init_error);
            }
            const ErrorCode address_error =
                validate_address_claims(first.address_claims, context.source_ip,
                                        config_.authorized_multihoming_addresses);
            if (address_error != ErrorCode::none) {
                return make_rejection(address_error);
            }
            return make_acceptance();
        }

        if (first.type == kChunkCookieEcho) {
            if (first.value_length != kCookieLength) {
                return make_rejection(ErrorCode::malformed_cookie);
            }
            std::vector<std::uint8_t> cookie_bytes(
                data + first.value_offset, data + first.offset + first.length);
            CookieData cookie;
            const ErrorCode cookie_error =
                decode_cookie(config_, cookie_bytes, cookie);
            if (cookie_error != ErrorCode::none) {
                return make_rejection(cookie_error);
            }
            const ErrorCode time_error =
                check_cookie_time(config_, cookie, now_epoch_seconds);
            if (time_error != ErrorCode::none) {
                return make_rejection(time_error);
            }
            if (!cookie_binding_inbound_matches(cookie, parsed, context)) {
                if (cookie.peer_tag != parsed.header.verification_tag) {
                    return make_rejection(
                        ErrorCode::cookie_verification_tag_mismatch);
                }
                return make_rejection(ErrorCode::cookie_binding_mismatch);
            }

            for (std::size_t i = 1; i < parsed.packet.chunks.size(); ++i) {
                const SctpChunk& chunk = parsed.packet.chunks[i];
                if (chunk.type == kChunkInit || chunk.type == kChunkInitAck ||
                    chunk.type == kChunkCookieEcho ||
                    chunk.type == kChunkCookieAck) {
                    return make_rejection(ErrorCode::unexpected_chunk, i);
                }
            }

            AssociationView association;
            association.inbound_verification_tag = cookie.peer_tag;
            association.outbound_verification_tag = cookie.init_tag;
            const AssociationKey key = inbound_key(parsed, context);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                associations_[key] = association;
            }
            return make_acceptance();
        }

        if (first.type == kChunkCookieAck) {
            const AssociationKey key = inbound_key(parsed, context);
            std::lock_guard<std::mutex> lock(mutex_);
            const auto iterator = associations_.find(key);
            if (iterator == associations_.end()) {
                return make_rejection(ErrorCode::association_not_found);
            }
            if (parsed.header.verification_tag !=
                iterator->second.inbound_verification_tag) {
                return make_rejection(ErrorCode::verification_tag_mismatch);
            }
            return make_acceptance();
        }

        if (first.type == kChunkInitAck) {
            if (parsed.packet.chunks.size() != 1U ||
                parsed.header.verification_tag == 0U) {
                return make_rejection(ErrorCode::init_ack_malformed);
            }
            InitFields fields;
            if (!parse_init_fields(data, first, fields)) {
                return make_rejection(ErrorCode::init_ack_malformed);
            }
            const ErrorCode field_error = validate_init_parameters(fields);
            if (field_error != ErrorCode::none) {
                return make_rejection(field_error);
            }
            const ErrorCode address_error =
                validate_address_claims(first.address_claims, context.source_ip,
                                        config_.authorized_multihoming_addresses);
            if (address_error != ErrorCode::none) {
                return make_rejection(address_error);
            }
            return make_acceptance();
        }

        const AssociationKey key = inbound_key(parsed, context);
        std::uint32_t expected_tag = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto iterator = associations_.find(key);
            if (iterator == associations_.end()) {
                return make_rejection(ErrorCode::association_not_found);
            }
            expected_tag = iterator->second.inbound_verification_tag;
        }
        const ErrorCode generic_error =
            validate_generic_chunks(data, length, parsed, context, config_,
                                    config_.authorized_multihoming_addresses,
                                    expected_tag);
        if (generic_error != ErrorCode::none) {
            return make_rejection(generic_error);
        }
        return make_acceptance();
    }

    if (first.type == kChunkInitAck) {
        if (parsed.packet.chunks.size() != 1U ||
            parsed.header.verification_tag == 0U) {
            return make_rejection(ErrorCode::init_ack_malformed);
        }
        InitFields fields;
        if (!parse_init_fields(data, first, fields)) {
            return make_rejection(ErrorCode::init_ack_malformed);
        }
        const ErrorCode field_error = validate_init_parameters(fields);
        if (field_error != ErrorCode::none) {
            return make_rejection(field_error);
        }

        const Parameter* cookie_parameter = nullptr;
        for (const Parameter& parameter : first.parameters) {
            if (parameter.type == kParamStateCookie) {
                cookie_parameter = &parameter;
                break;
            }
        }
        if (cookie_parameter == nullptr ||
            cookie_parameter->length < 4U + kCookieLength) {
            return make_rejection(ErrorCode::malformed_cookie);
        }
        const std::size_t cookie_length =
            static_cast<std::size_t>(cookie_parameter->length) - 4U;
        if (cookie_length != kCookieLength) {
            return make_rejection(ErrorCode::malformed_cookie);
        }
        std::vector<std::uint8_t> cookie_bytes(
            data + cookie_parameter->offset + 4U,
            data + cookie_parameter->offset + cookie_parameter->length);
        CookieData cookie;
        const ErrorCode cookie_error =
            decode_cookie(config_, cookie_bytes, cookie);
        if (cookie_error != ErrorCode::none) {
            return make_rejection(cookie_error);
        }
        const ErrorCode time_error =
            check_cookie_time(config_, cookie, now_epoch_seconds);
        if (time_error != ErrorCode::none) {
            return make_rejection(time_error);
        }
        if (!cookie_binding_outbound_matches(cookie, parsed, context)) {
            return make_rejection(ErrorCode::cookie_binding_mismatch);
        }
        if (fields.initiate_tag != cookie.peer_tag) {
            return make_rejection(ErrorCode::cookie_verification_tag_mismatch);
        }
        const ErrorCode address_error =
            validate_address_claims(first.address_claims, context.source_ip,
                                    config_.local_addresses);
        if (address_error != ErrorCode::none) {
            return make_rejection(address_error);
        }
        return make_acceptance();
    }

    if (first.type == kChunkCookieAck) {
        const AssociationKey key = outbound_key(parsed, context);
        std::lock_guard<std::mutex> lock(mutex_);
        const auto iterator = associations_.find(key);
        if (iterator == associations_.end()) {
            return make_rejection(ErrorCode::association_not_found);
        }
        if (parsed.header.verification_tag !=
            iterator->second.outbound_verification_tag) {
            return make_rejection(ErrorCode::verification_tag_mismatch);
        }
        return make_acceptance();
    }

    const AssociationKey key = outbound_key(parsed, context);
    std::uint32_t expected_tag = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto iterator = associations_.find(key);
        if (iterator == associations_.end()) {
            return make_rejection(ErrorCode::association_not_found);
        }
        expected_tag = iterator->second.outbound_verification_tag;
    }
    const ErrorCode generic_error =
        validate_generic_chunks(data, length, parsed, context, config_,
                                config_.local_addresses, expected_tag);
    if (generic_error != ErrorCode::none) {
        return make_rejection(generic_error);
    }
    return make_acceptance();
}

InitAckBuildResult SctpFirewall::build_init_ack(
    const std::uint8_t* data, std::size_t length,
    const PacketContext& context, std::uint64_t now_epoch_seconds) const {
    InitAckBuildResult result;
    if (config_.cookie_key.size() < 16U) {
        result.error = ErrorCode::invalid_configuration;
        return result;
    }
    if (config_.advertised_receiver_window < kMinimumReceiverWindow) {
        result.error = ErrorCode::init_window_too_small;
        return result;
    }
    if (config_.outbound_streams == 0U || config_.inbound_streams == 0U) {
        result.error = ErrorCode::init_zero_streams;
        return result;
    }

    const ParseResult parsed = parse_sctp_packet(data, length, true);
    if (!parsed.ok()) {
        result.error = parsed.error;
        return result;
    }
    if (parsed.packet.chunks.empty()) {
        result.error = ErrorCode::unexpected_chunk;
        return result;
    }
    const SctpChunk& init_chunk = parsed.packet.chunks[0];
    InitFields fields;
    result.error = validate_init_packet(data, parsed, fields);
    if (result.error != ErrorCode::none) {
        return result;
    }
    result.error =
        validate_address_claims(init_chunk.address_claims, context.source_ip,
                                config_.authorized_multihoming_addresses);
    if (result.error != ErrorCode::none) {
        return result;
    }

    std::vector<AddressClaim> local_claims;
    for (const IpAddress& local : config_.local_addresses) {
        AddressClaim claim;
        claim.address = local;
        local_claims.push_back(claim);
    }
    result.error =
        validate_address_claims(local_claims, context.source_ip,
                                config_.local_addresses);
    if (result.error != ErrorCode::none) {
        return result;
    }

    const std::uint32_t local_tag =
        derive_tag(config_, 1U, context, parsed.header.source_port,
                   parsed.header.destination_port, fields.initiate_tag,
                   now_epoch_seconds);
    const std::uint32_t initial_tsn =
        derive_tag(config_, 2U, context, parsed.header.source_port,
                   parsed.header.destination_port, fields.initiate_tag,
                   now_epoch_seconds);

    CookieData cookie;
    cookie.timestamp = now_epoch_seconds;
    cookie.source_port = parsed.header.source_port;
    cookie.destination_port = parsed.header.destination_port;
    cookie.init_tag = fields.initiate_tag;
    cookie.peer_tag = local_tag;
    cookie.source_ip = context.source_ip;
    cookie.destination_ip = context.destination_ip;
    result.response.cookie = encode_cookie(config_, cookie);
    result.response.initiate_tag = local_tag;

    std::vector<std::uint8_t> init_ack_value(16U, 0U);
    write_be32(init_ack_value.data(), local_tag);
    write_be32(init_ack_value.data() + 4U, config_.advertised_receiver_window);
    write_be16(init_ack_value.data() + 8U, config_.outbound_streams);
    write_be16(init_ack_value.data() + 10U, config_.inbound_streams);
    write_be32(init_ack_value.data() + 12U, initial_tsn);
    append_parameter(init_ack_value, kParamStateCookie, result.response.cookie);
    for (const IpAddress& local : config_.local_addresses) {
        if (local.is_v4()) {
            std::vector<std::uint8_t> value(4U, 0U);
            value[0] = local.bytes[0];
            value[1] = local.bytes[1];
            value[2] = local.bytes[2];
            value[3] = local.bytes[3];
            append_parameter(init_ack_value, kParamIpv4Address, value);
        } else {
            std::vector<std::uint8_t> value(local.bytes.begin(),
                                            local.bytes.end());
            append_parameter(init_ack_value, kParamIpv6Address, value);
        }
    }

    std::vector<std::uint8_t> packet(kCommonHeaderLength, 0U);
    write_be16(packet.data(), parsed.header.destination_port);
    write_be16(packet.data() + 2U, parsed.header.source_port);
    write_be32(packet.data() + 4U, fields.initiate_tag);
    if (!append_chunk(packet, kChunkInitAck, 0U, init_ack_value)) {
        result.error = ErrorCode::init_ack_malformed;
        return result;
    }
    set_checksum(packet);
    result.response.packet = std::move(packet);
    result.ok = true;
    result.error = ErrorCode::none;
    return result;
}

InitAckBuildResult SctpFirewall::build_init_ack(
    const std::vector<std::uint8_t>& packet, const PacketContext& context,
    std::uint64_t now_epoch_seconds) const {
    return build_init_ack(packet.data(), packet.size(), context,
                          now_epoch_seconds);
}

std::optional<AssociationView> SctpFirewall::association(
    const IpAddress& peer_ip, const IpAddress& local_ip,
    std::uint16_t peer_port, std::uint16_t local_port) const {
    AssociationKey key;
    key.peer_ip = peer_ip;
    key.local_ip = local_ip;
    key.peer_port = peer_port;
    key.local_port = local_port;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = associations_.find(key);
    if (iterator == associations_.end()) {
        return std::nullopt;
    }
    return iterator->second;
}
