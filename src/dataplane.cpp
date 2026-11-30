#include "sdn/dataplane.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace sdn {
namespace {

constexpr std::size_t kGeneveBaseLength = 8U;
constexpr std::size_t kGeneveOptionHeaderLength = 4U;
constexpr std::size_t kIpv4MinimumHeaderLength = 20U;
constexpr std::size_t kTcpMinimumHeaderLength = 20U;
constexpr std::size_t kUdpHeaderLength = 8U;
constexpr std::uint8_t kIpProtocolIcmp = 1U;
constexpr std::uint8_t kIpProtocolTcp = 6U;
constexpr std::uint8_t kIpProtocolUdp = 17U;

constexpr std::uint8_t kTcpFlagFin = 0x01U;
constexpr std::uint8_t kTcpFlagSyn = 0x02U;
constexpr std::uint8_t kTcpFlagRst = 0x04U;
constexpr std::uint8_t kTcpFlagAck = 0x10U;

std::uint16_t read_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t read_be24(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16U) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           static_cast<std::uint32_t>(data[2]);
}

std::uint32_t read_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void write_be16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    data[1] = static_cast<std::uint8_t>(value & 0xffU);
}

void write_be24(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    data[2] = static_cast<std::uint8_t>(value & 0xffU);
}

std::uint32_t fold_checksum(std::uint32_t sum) noexcept {
    sum = (sum & 0xffffU) + (sum >> 16U);
    sum = (sum & 0xffffU) + (sum >> 16U);
    return sum & 0xffffU;
}

std::uint16_t add_checksum_words(std::uint32_t sum,
                                 ByteView bytes) noexcept {
    std::size_t offset = 0;
    while ((offset + 2U) <= bytes.size) {
        sum += read_be16(bytes.data + offset);
        offset += 2U;
    }
    if (offset < bytes.size) {
        sum += static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes.data[offset]) << 8U);
    }
    return static_cast<std::uint16_t>(~fold_checksum(sum));
}

std::uint32_t add_raw_checksum_words(std::uint32_t sum,
                                     ByteView bytes) noexcept {
    std::size_t offset = 0;
    while ((offset + 2U) <= bytes.size) {
        sum += read_be16(bytes.data + offset);
        offset += 2U;
    }
    if (offset < bytes.size) {
        sum += static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes.data[offset]) << 8U);
    }
    return sum;
}

void checksum_replace_word(std::uint16_t& checksum, std::uint16_t old_word,
                           std::uint16_t new_word) noexcept {
    if (old_word == new_word) {
        return;
    }
    std::uint32_t sum = static_cast<std::uint16_t>(~checksum);
    sum += static_cast<std::uint16_t>(~old_word);
    sum += static_cast<std::uint32_t>(new_word);
    checksum = static_cast<std::uint16_t>(~fold_checksum(sum));
}

void checksum_replace_address(std::uint16_t& checksum,
                              const Ipv4Address& old_address,
                              const Ipv4Address& new_address) noexcept {
    const std::uint16_t old_high =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(old_address.bytes[0])
                                    << 8U) |
                                   static_cast<std::uint16_t>(old_address.bytes[1]));
    const std::uint16_t old_low =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(old_address.bytes[2])
                                    << 8U) |
                                   static_cast<std::uint16_t>(old_address.bytes[3]));
    const std::uint16_t new_high =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(new_address.bytes[0])
                                    << 8U) |
                                   static_cast<std::uint16_t>(new_address.bytes[1]));
    const std::uint16_t new_low =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(new_address.bytes[2])
                                    << 8U) |
                                   static_cast<std::uint16_t>(new_address.bytes[3]));
    checksum_replace_word(checksum, old_high, new_high);
    checksum_replace_word(checksum, old_low, new_low);
}

bool range_ok(std::size_t offset, std::size_t length,
              std::size_t total) noexcept {
    return offset <= total && length <= (total - offset);
}

Ipv4Address address_at(const std::uint8_t* data) noexcept {
    return Ipv4Address{data[0], data[1], data[2], data[3]};
}

void write_address(std::uint8_t* data, const Ipv4Address& address) noexcept {
    data[0] = address.bytes[0];
    data[1] = address.bytes[1];
    data[2] = address.bytes[2];
    data[3] = address.bytes[3];
}

bool serial_before(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    const std::uint32_t distance = rhs - lhs;
    return distance != 0U && distance < 0x80000000U;
}

bool serial_at_or_before(std::uint32_t lhs, std::uint32_t rhs) noexcept {
    return lhs == rhs || serial_before(lhs, rhs);
}

bool serial_in_window(std::uint32_t value, std::uint32_t anchor,
                      std::uint32_t width) noexcept {
    const std::uint32_t lower = anchor - width;
    const std::uint32_t upper = anchor + width;
    return serial_at_or_before(lower, value) &&
           serial_at_or_before(value, upper);
}

std::uint32_t scaled_window(std::uint16_t advertised_window,
                            std::uint8_t scale) noexcept {
    const std::uint32_t base = static_cast<std::uint32_t>(advertised_window);
    if (scale >= 31U) {
        return 0x7fffffffU;
    }
    const std::uint32_t result = base << static_cast<unsigned int>(scale);
    return result > 0x3fffffffU ? 0x3fffffffU : result;
}

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::Truncated:
            return "truncated";
        case Status::InvalidVersion:
            return "invalid version";
        case Status::InvalidOptionLength:
            return "invalid option length";
        case Status::InvalidOption:
            return "invalid option";
        case Status::UnknownCriticalOption:
            return "unknown critical option";
        case Status::BufferTooSmall:
            return "buffer too small";
        case Status::InvalidPacket:
            return "invalid packet";
        case Status::InvalidIpv4:
            return "invalid IPv4 packet";
        case Status::FragmentedPacket:
            return "fragmented packet";
        case Status::InvalidChecksum:
            return "invalid checksum";
        case Status::UnsupportedProtocol:
            return "unsupported protocol";
        case Status::NoConnection:
            return "no matching connection";
        case Status::CapacityExceeded:
            return "connection table capacity exceeded";
        case Status::PortPoolExhausted:
            return "NAT port pool exhausted";
        case Status::OutOfWindow:
            return "TCP segment outside tracked window";
        case Status::InvalidTransition:
            return "invalid TCP state transition";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::ConfigError:
            return "invalid configuration";
    }
    return "unknown status";
}

const char* tcp_state_name(TcpState state) noexcept {
    switch (state) {
        case TcpState::SynSent:
            return "SYN_SENT";
        case TcpState::SynRecv:
            return "SYN_RECV";
        case TcpState::Established:
            return "ESTABLISHED";
        case TcpState::FinWait:
            return "FIN_WAIT";
        case TcpState::TimeWait:
            return "TIME_WAIT";
        case TcpState::Closed:
            return "CLOSED";
    }
    return "UNKNOWN";
}

std::string Ipv4Address::to_string() const {
    return std::to_string(static_cast<unsigned int>(bytes[0])) + "." +
           std::to_string(static_cast<unsigned int>(bytes[1])) + "." +
           std::to_string(static_cast<unsigned int>(bytes[2])) + "." +
           std::to_string(static_cast<unsigned int>(bytes[3]));
}

std::uint16_t internet_checksum(ByteView bytes) noexcept {
    if (bytes.data == nullptr) {
        return 0xffffU;
    }
    return add_checksum_words(0U, bytes);
}

std::uint16_t transport_checksum(Ipv4Address source, Ipv4Address destination,
                                 std::uint8_t protocol,
                                 ByteView segment) noexcept {
    if (segment.data == nullptr) {
        return 0xffffU;
    }
    std::uint32_t sum = 0U;
    const std::uint16_t source_high = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(source.bytes[0]) << 8U) |
        static_cast<std::uint16_t>(source.bytes[1]));
    const std::uint16_t source_low = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(source.bytes[2]) << 8U) |
        static_cast<std::uint16_t>(source.bytes[3]));
    const std::uint16_t destination_high = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(destination.bytes[0]) << 8U) |
        static_cast<std::uint16_t>(destination.bytes[1]));
    const std::uint16_t destination_low = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(destination.bytes[2]) << 8U) |
        static_cast<std::uint16_t>(destination.bytes[3]));
    sum += source_high;
    sum += source_low;
    sum += destination_high;
    sum += destination_low;
    sum += static_cast<std::uint16_t>(protocol);
    const std::size_t segment_length = segment.size;
    if (segment_length > static_cast<std::size_t>(
                             std::numeric_limits<std::uint16_t>::max())) {
        return 0U;
    }
    sum += static_cast<std::uint16_t>(segment_length);
    sum = add_raw_checksum_words(sum, segment);
    return static_cast<std::uint16_t>(~fold_checksum(sum));
}

// ---------------------------------------------------------------------------
// Geneve
// ---------------------------------------------------------------------------

void GeneveOptionRegistry::allow(GeneveOptionKey key) {
    if (!contains(key)) {
        keys_.push_back(key);
    }
}

void GeneveOptionRegistry::allow(std::uint16_t option_class,
                                 std::uint8_t option_type) {
    allow(GeneveOptionKey{option_class, option_type});
}

void GeneveOptionRegistry::clear() noexcept {
    keys_.clear();
}

bool GeneveOptionRegistry::contains(GeneveOptionKey key) const noexcept {
    return std::find(keys_.begin(), keys_.end(), key) != keys_.end();
}

GeneveDecodeResult decode_geneve(ByteView bytes,
                                 const GeneveOptionRegistry& registry) {
    GeneveDecodeResult result;
    if (bytes.size < kGeneveBaseLength || bytes.data == nullptr) {
        result.status = Status::Truncated;
        return result;
    }

    const std::uint16_t word0 = read_be16(bytes.data);
    const std::uint8_t version =
        static_cast<std::uint8_t>((word0 >> 14U) & 0x03U);
    if (version != 0U) {
        result.status = Status::InvalidVersion;
        result.packet.version = version;
        return result;
    }

    const std::size_t option_length =
        static_cast<std::size_t>((word0 >> 8U) & 0x3fU) * 4U;
    if (!range_ok(kGeneveBaseLength, option_length, bytes.size)) {
        result.status = Status::InvalidOptionLength;
        return result;
    }

    GenevePacket packet;
    packet.version = version;
    packet.oam = (word0 & 0x0080U) != 0U;
    packet.critical = (word0 & 0x0040U) != 0U;
    packet.protocol_type = read_be16(bytes.data + 2U);
    packet.vni = read_be24(bytes.data + 4U);

    const std::size_t options_begin = kGeneveBaseLength;
    const std::size_t options_end = options_begin + option_length;
    std::size_t cursor = options_begin;
    while (cursor < options_end) {
        if (!range_ok(cursor, kGeneveOptionHeaderLength, options_end)) {
            result.status = Status::InvalidOptionLength;
            return result;
        }

        const std::uint8_t option_control = bytes.data[cursor + 3U];
        const std::size_t data_length =
            static_cast<std::size_t>(option_control & 0x1fU);
        const bool critical = (option_control & 0x80U) != 0U;
        const std::size_t padded_length =
            (kGeneveOptionHeaderLength + data_length + 3U) & ~std::size_t{3U};
        if (!range_ok(cursor, padded_length, options_end)) {
            result.status = Status::InvalidOptionLength;
            return result;
        }

        GeneveOptionKey key{read_be16(bytes.data + cursor),
                            bytes.data[cursor + 2U]};
        if (registry.contains(key)) {
            GeneveOption option;
            option.option_class = key.option_class;
            option.option_type = key.option_type;
            option.critical = critical;
            option.data.assign(bytes.data + cursor + kGeneveOptionHeaderLength,
                               bytes.data + cursor + kGeneveOptionHeaderLength +
                                   data_length);
            packet.options.push_back(std::move(option));
        } else if (critical) {
            result.status = Status::UnknownCriticalOption;
            result.packet = std::move(packet);
            result.rejected_option = key;
            result.bytes_consumed = cursor;
            return result;
        }
        cursor += padded_length;
    }

    packet.payload.assign(bytes.data + options_end,
                          bytes.data + bytes.size);
    result.status = Status::Ok;
    result.packet = std::move(packet);
    result.bytes_consumed = options_end;
    return result;
}

GeneveDecodeResult decode_geneve(ByteView bytes) {
    const GeneveOptionRegistry empty_registry;
    return decode_geneve(bytes, empty_registry);
}

Status encode_geneve(const GenevePacket& packet,
                     std::vector<std::uint8_t>& out) {
    out.clear();
    if (packet.version != 0U) {
        return Status::InvalidVersion;
    }
    if (packet.vni > 0x00ffffffU) {
        return Status::InvalidArgument;
    }

    std::size_t option_bytes = 0U;
    for (const GeneveOption& option : packet.options) {
        if (option.data.size() > 31U) {
            return Status::InvalidOptionLength;
        }
        option_bytes +=
            (kGeneveOptionHeaderLength + option.data.size() + 3U) &
            ~std::size_t{3U};
    }
    if (option_bytes > (0x3fU * 4U)) {
        return Status::InvalidOptionLength;
    }

    std::uint16_t word0 = static_cast<std::uint16_t>(
        (option_bytes / 4U) << 8U);
    if (packet.oam) {
        word0 = static_cast<std::uint16_t>(word0 | 0x0080U);
    }
    if (packet.critical) {
        word0 = static_cast<std::uint16_t>(word0 | 0x0040U);
    }

    const std::size_t total =
        kGeneveBaseLength + option_bytes + packet.payload.size();
    out.reserve(total);
    out.resize(kGeneveBaseLength, 0U);
    write_be16(out.data(), word0);
    write_be16(out.data() + 2U, packet.protocol_type);
    write_be24(out.data() + 4U, packet.vni);
    out[7] = 0U;

    for (const GeneveOption& option : packet.options) {
        const std::size_t offset = out.size();
        const std::size_t padded =
            (kGeneveOptionHeaderLength + option.data.size() + 3U) &
            ~std::size_t{3U};
        out.resize(offset + padded, 0U);
        write_be16(out.data() + offset, option.option_class);
        out[offset + 2U] = option.option_type;
        std::uint8_t control =
            static_cast<std::uint8_t>(option.data.size() & 0x1fU);
        if (option.critical) {
            control = static_cast<std::uint8_t>(control | 0x80U);
        }
        out[offset + 3U] = control;
        std::copy(option.data.begin(), option.data.end(),
                  out.begin() + static_cast<std::ptrdiff_t>(
                                     offset + kGeneveOptionHeaderLength));
    }

    out.insert(out.end(), packet.payload.begin(), packet.payload.end());
    return Status::Ok;
}

namespace {

struct IpInfo {
    std::size_t header_length{0};
    std::size_t total_length{0};
    std::size_t transport_length{0};
    std::uint8_t protocol{0};
    Ipv4Address source{};
    Ipv4Address destination{};
    bool fragmented{false};
};

struct TcpInfo {
    std::size_t header_length{0};
    std::size_t payload_length{0};
    std::uint32_t sequence{0};
    std::uint32_t acknowledgement{0};
    std::uint16_t window{0};
    std::uint8_t flags{0};
    bool window_scale_present{false};
    std::uint8_t window_scale{0};

    [[nodiscard]] bool syn() const noexcept {
        return (flags & kTcpFlagSyn) != 0U;
    }
    [[nodiscard]] bool ack() const noexcept {
        return (flags & kTcpFlagAck) != 0U;
    }
    [[nodiscard]] bool fin() const noexcept {
        return (flags & kTcpFlagFin) != 0U;
    }
    [[nodiscard]] bool rst() const noexcept {
        return (flags & kTcpFlagRst) != 0U;
    }
};

struct UdpInfo {
    std::size_t length{0};
};

struct InnerInfo {
    std::size_t ip_offset{0};
    std::size_t ip_header_length{0};
    std::size_t transport_offset{0};
    std::size_t available_transport_length{0};
    std::uint8_t protocol{0};
    Ipv4Address source{};
    Ipv4Address destination{};
    std::uint16_t source_port{0};
    std::uint16_t destination_port{0};
    bool transport_checksum_available{false};
};

Status parse_ipv4(ByteView packet, bool validate_checksum, IpInfo& info) {
    if (packet.data == nullptr || packet.size < kIpv4MinimumHeaderLength) {
        return Status::Truncated;
    }
    if ((packet.data[0] >> 4U) != 4U) {
        return Status::InvalidIpv4;
    }
    const std::size_t header_length =
        static_cast<std::size_t>(packet.data[0] & 0x0fU) * 4U;
    if (header_length < kIpv4MinimumHeaderLength ||
        header_length > packet.size) {
        return Status::InvalidIpv4;
    }

    const std::size_t total_length = static_cast<std::size_t>(
        read_be16(packet.data + 2U));
    if (total_length < header_length || total_length > packet.size) {
        return Status::InvalidIpv4;
    }
    if (validate_checksum &&
        internet_checksum(ByteView(packet.data, header_length)) != 0U) {
        return Status::InvalidChecksum;
    }

    const std::uint16_t fragment = read_be16(packet.data + 6U);
    info.header_length = header_length;
    info.total_length = total_length;
    info.transport_length = total_length - header_length;
    info.protocol = packet.data[9U];
    info.source = address_at(packet.data + 12U);
    info.destination = address_at(packet.data + 16U);
    info.fragmented =
        (fragment & 0x2000U) != 0U || (fragment & 0x1fffU) != 0U;
    return Status::Ok;
}

Status parse_tcp(ByteView segment, Ipv4Address source,
                 Ipv4Address destination, TcpInfo& info) {
    if (segment.data == nullptr ||
        segment.size < kTcpMinimumHeaderLength) {
        return Status::Truncated;
    }
    const std::size_t header_length =
        static_cast<std::size_t>((segment.data[12U] >> 4U) & 0x0fU) * 4U;
    if (header_length < kTcpMinimumHeaderLength ||
        header_length > segment.size) {
        return Status::InvalidPacket;
    }

    std::size_t cursor = kTcpMinimumHeaderLength;
    while (cursor < header_length) {
        const std::uint8_t kind = segment.data[cursor];
        if (kind == 0U) {
            break;
        }
        if (kind == 1U) {
            ++cursor;
            continue;
        }
        if ((cursor + 2U) > header_length) {
            return Status::InvalidOptionLength;
        }
        const std::size_t option_length =
            static_cast<std::size_t>(segment.data[cursor + 1U]);
        if (option_length < 2U ||
            !range_ok(cursor, option_length, header_length)) {
            return Status::InvalidOptionLength;
        }
        if (kind == 3U && option_length == 3U) {
            info.window_scale_present = true;
            info.window_scale = segment.data[cursor + 2U];
        }
        cursor += option_length;
    }

    if (transport_checksum(source, destination, kIpProtocolTcp, segment) !=
        0U) {
        return Status::InvalidChecksum;
    }

    info.header_length = header_length;
    info.payload_length = segment.size - header_length;
    info.sequence = read_be32(segment.data + 4U);
    info.acknowledgement = read_be32(segment.data + 8U);
    info.flags = segment.data[13U];
    info.window = read_be16(segment.data + 14U);
    return Status::Ok;
}

Status parse_udp(ByteView segment, Ipv4Address source,
                 Ipv4Address destination, UdpInfo& info) {
    if (segment.data == nullptr || segment.size < kUdpHeaderLength) {
        return Status::Truncated;
    }
    const std::size_t udp_length =
        static_cast<std::size_t>(read_be16(segment.data + 4U));
    if (udp_length < kUdpHeaderLength || udp_length > segment.size) {
        return Status::InvalidPacket;
    }
    const std::uint16_t checksum = read_be16(segment.data + 6U);
    if (checksum != 0U &&
        transport_checksum(source, destination, kIpProtocolUdp,
                           ByteView(segment.data, udp_length)) != 0U) {
        return Status::InvalidChecksum;
    }
    info.length = udp_length;
    return Status::Ok;
}

Status parse_inner(ByteView quoted, InnerInfo& info) {
    if (quoted.data == nullptr || quoted.size < kIpv4MinimumHeaderLength) {
        return Status::Truncated;
    }
    if ((quoted.data[0] >> 4U) != 4U) {
        return Status::InvalidIpv4;
    }
    const std::size_t header_length =
        static_cast<std::size_t>(quoted.data[0] & 0x0fU) * 4U;
    if (header_length < kIpv4MinimumHeaderLength ||
        header_length > quoted.size) {
        return Status::InvalidIpv4;
    }
    if (internet_checksum(ByteView(quoted.data, header_length)) != 0U) {
        return Status::InvalidChecksum;
    }
    const std::size_t inner_total_length =
        static_cast<std::size_t>(read_be16(quoted.data + 2U));
    if (inner_total_length < (header_length + 4U)) {
        return Status::InvalidIpv4;
    }

    const std::uint8_t protocol = quoted.data[9U];
    if (protocol != kIpProtocolTcp && protocol != kIpProtocolUdp) {
        return Status::UnsupportedProtocol;
    }
    const std::size_t available = quoted.size - header_length;
    const std::size_t declared_transport_length =
        inner_total_length - header_length;
    const std::size_t effective_transport_length =
        available < declared_transport_length ? available
                                              : declared_transport_length;
    if (effective_transport_length < 4U) {
        return Status::Truncated;
    }

    info.ip_offset = 0U;
    info.ip_header_length = header_length;
    info.transport_offset = header_length;
    info.available_transport_length = effective_transport_length;
    info.protocol = protocol;
    info.source = address_at(quoted.data + 12U);
    info.destination = address_at(quoted.data + 16U);
    info.source_port = read_be16(quoted.data + header_length);
    info.destination_port = read_be16(quoted.data + header_length + 2U);
    const std::size_t checksum_offset =
        protocol == kIpProtocolTcp ? 16U : 6U;
    info.transport_checksum_available =
        effective_transport_length >= (checksum_offset + 2U);
    return Status::Ok;
}

bool adjust_transport_checksum(std::uint8_t* packet,
                               std::size_t packet_size,
                               std::size_t transport_offset,
                               std::uint8_t protocol,
                               const Endpoint& old_source,
                               const Endpoint& new_source,
                               const Endpoint& old_destination,
                               const Endpoint& new_destination,
                               bool checksum_required,
                               std::size_t transport_length) {
    const std::size_t checksum_offset =
        protocol == kIpProtocolTcp ? 16U : 6U;
    const std::size_t packet_available =
        transport_offset <= packet_size ? packet_size - transport_offset : 0U;
    const std::size_t available =
        packet_available < transport_length ? packet_available
                                            : transport_length;
    if (available < (checksum_offset + 2U)) {
        return !checksum_required;
    }

    std::uint8_t* checksum_field =
        packet + transport_offset + checksum_offset;
    std::uint16_t checksum = read_be16(checksum_field);
    if (protocol == kIpProtocolUdp && checksum == 0U) {
        return true;
    }

    checksum_replace_address(checksum, old_source.address,
                             new_source.address);
    checksum_replace_address(checksum, old_destination.address,
                             new_destination.address);
    checksum_replace_word(checksum, old_source.port, new_source.port);
    checksum_replace_word(checksum, old_destination.port,
                          new_destination.port);
    if (protocol == kIpProtocolUdp && checksum == 0U) {
        checksum = 0xffffU;
    }
    write_be16(checksum_field, checksum);
    return true;
}

void recompute_ipv4_checksum(std::vector<std::uint8_t>& packet,
                             std::size_t ip_offset,
                             std::size_t header_length) {
    if (!range_ok(ip_offset, header_length, packet.size()) ||
        header_length < kIpv4MinimumHeaderLength) {
        return;
    }
    packet[ip_offset + 10U] = 0U;
    packet[ip_offset + 11U] = 0U;
    const std::uint16_t checksum =
        internet_checksum(ByteView(packet.data() + ip_offset, header_length));
    write_be16(packet.data() + ip_offset + 10U, checksum);
}

void recompute_icmp_checksum(std::vector<std::uint8_t>& packet,
                             std::size_t icmp_offset,
                             std::size_t icmp_length) {
    if (!range_ok(icmp_offset, icmp_length, packet.size()) ||
        icmp_length < 4U) {
        return;
    }
    packet[icmp_offset + 2U] = 0U;
    packet[icmp_offset + 3U] = 0U;
    const std::uint16_t checksum =
        internet_checksum(ByteView(packet.data() + icmp_offset, icmp_length));
    write_be16(packet.data() + icmp_offset + 2U, checksum);
}

void rewrite_endpoint(std::vector<std::uint8_t>& packet,
                      std::size_t ip_offset,
                      std::size_t transport_offset,
                      bool source,
                      const Endpoint& endpoint) {
    const std::size_t address_offset =
        ip_offset + (source ? 12U : 16U);
    const std::size_t port_offset =
        transport_offset + (source ? 0U : 2U);
    write_address(packet.data() + address_offset, endpoint.address);
    write_be16(packet.data() + port_offset, endpoint.port);
}

}  // namespace

// ---------------------------------------------------------------------------
// Connection tracking and NAT
// ---------------------------------------------------------------------------

ConntrackTable::ConntrackTable(ConntrackConfig config)
    : config_(config) {}

void ConntrackTable::set_time(std::uint64_t now_ms) noexcept {
    now_ms_ = now_ms;
}

void ConntrackTable::advance_time(std::uint64_t delta_ms) noexcept {
    now_ms_ = saturating_add(now_ms_, delta_ms);
}

std::uint64_t ConntrackTable::saturating_add(std::uint64_t value,
                                             std::uint64_t delta) noexcept {
    if (delta > (std::numeric_limits<std::uint64_t>::max() - value)) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return value + delta;
}

Status ConntrackTable::add_dnat_rule(const DnatRule& rule) {
    if ((rule.protocol != TransportProtocol::Tcp &&
         rule.protocol != TransportProtocol::Udp) ||
        rule.external_service.port == 0U ||
        rule.internal_destination.port == 0U ||
        rule.external_service.address == Ipv4Address{} ||
        rule.internal_destination.address == Ipv4Address{}) {
        return Status::InvalidArgument;
    }
    for (const DnatRule& existing : dnat_rules_) {
        if (existing.protocol == rule.protocol &&
            existing.external_service == rule.external_service) {
            return Status::InvalidArgument;
        }
    }
    dnat_rules_.push_back(rule);
    return Status::Ok;
}

void ConntrackTable::clear_dnat_rules() noexcept {
    dnat_rules_.clear();
}

ConntrackTable::Connection* ConntrackTable::find_outbound(
    std::uint8_t protocol, const Endpoint& source,
    const Endpoint& destination) {
    const TransportProtocol transport = static_cast<TransportProtocol>(protocol);
    for (Connection& entry : entries_) {
        if (entry.protocol == transport &&
            entry.internal_endpoint == source &&
            entry.external_endpoint == destination) {
            return &entry;
        }
    }
    return nullptr;
}

ConntrackTable::Connection* ConntrackTable::find_inbound(
    std::uint8_t protocol, const Endpoint& source,
    const Endpoint& destination) {
    const TransportProtocol transport = static_cast<TransportProtocol>(protocol);
    for (Connection& entry : entries_) {
        if (entry.protocol == transport &&
            entry.external_endpoint == source &&
            entry.translated_local_endpoint == destination) {
            return &entry;
        }
    }
    return nullptr;
}

const DnatRule* ConntrackTable::match_dnat(
    std::uint8_t protocol, const Endpoint& destination) const {
    for (const DnatRule& rule : dnat_rules_) {
        if (static_cast<std::uint8_t>(rule.protocol) == protocol &&
            rule.external_service == destination) {
            return &rule;
        }
    }
    return nullptr;
}

Status ConntrackTable::allocate_snat_endpoint(
    const Endpoint& internal_source, std::uint8_t protocol,
    Endpoint& result) const {
    if (!config_.enable_snat) {
        result = internal_source;
        return Status::Ok;
    }
    if (config_.snat_address == Ipv4Address{} ||
        config_.snat_port_min == 0U || config_.snat_port_max == 0U ||
        config_.snat_port_min > config_.snat_port_max) {
        return Status::ConfigError;
    }

    const TransportProtocol transport = static_cast<TransportProtocol>(protocol);
    std::array<std::uint64_t, 1024U> used{};
    const auto mark_used = [&used](std::uint16_t port) {
        const std::size_t word =
            static_cast<std::size_t>(port) / 64U;
        const unsigned int bit =
            static_cast<unsigned int>(port) & 63U;
        used[word] |= std::uint64_t{1U} << bit;
    };
    const auto is_used = [&used](std::uint16_t port) {
        const std::size_t word =
            static_cast<std::size_t>(port) / 64U;
        const unsigned int bit =
            static_cast<unsigned int>(port) & 63U;
        return (used[word] & (std::uint64_t{1U} << bit)) != 0U;
    };
    for (const Connection& entry : entries_) {
        if (entry.protocol == transport &&
            entry.translated_local_endpoint.address ==
                config_.snat_address) {
            mark_used(entry.translated_local_endpoint.port);
        }
    }

    if (config_.preserve_source_port && internal_source.port != 0U &&
        !is_used(internal_source.port)) {
        result = Endpoint{config_.snat_address, internal_source.port};
        return Status::Ok;
    }

    for (std::uint32_t candidate = config_.snat_port_min;
         candidate <= static_cast<std::uint32_t>(config_.snat_port_max);
         ++candidate) {
        const std::uint16_t port = static_cast<std::uint16_t>(candidate);
        if (!is_used(port)) {
            result = Endpoint{config_.snat_address, port};
            return Status::Ok;
        }
    }
    return Status::PortPoolExhausted;
}

std::uint64_t ConntrackTable::insert_entry(Connection entry) {
    entry.id = next_id_;
    ++next_id_;
    entries_.push_back(std::move(entry));
    return entries_.back().id;
}

void ConntrackTable::erase_entry(std::uint64_t id) {
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(),
                       [id](const Connection& entry) {
                           return entry.id == id;
                       }),
        entries_.end());
}

std::uint64_t ConntrackTable::timeout_for(const Connection& entry) const {
    if (entry.protocol == TransportProtocol::Udp) {
        return config_.udp_timeout_ms;
    }
    switch (entry.state) {
        case TcpState::SynSent:
        case TcpState::SynRecv:
            return config_.tcp_syn_timeout_ms;
        case TcpState::Established:
            return config_.tcp_established_timeout_ms;
        case TcpState::FinWait:
            return config_.tcp_fin_wait_timeout_ms;
        case TcpState::TimeWait:
            return config_.tcp_time_wait_timeout_ms;
        case TcpState::Closed:
            return config_.tcp_closed_timeout_ms;
    }
    return config_.tcp_established_timeout_ms;
}

bool ConntrackTable::entry_expired(const Connection& entry) const noexcept {
    return now_ms_ >= entry.expires_at_ms;
}

void ConntrackTable::refresh_timeout(Connection& entry) {
    entry.last_seen_ms = now_ms_;
    entry.expires_at_ms = saturating_add(now_ms_, timeout_for(entry));
}

std::size_t ConntrackTable::expire() {
    std::size_t removed = 0U;
    std::size_t index = 0U;
    while (index < entries_.size()) {
        Connection& entry = entries_[index];
        if (!entry_expired(entry)) {
            ++index;
            continue;
        }
        if (entry.protocol == TransportProtocol::Tcp &&
            entry.state == TcpState::TimeWait) {
            entry.state = TcpState::Closed;
            entry.last_seen_ms = now_ms_;
            entry.expires_at_ms =
                saturating_add(now_ms_, config_.tcp_closed_timeout_ms);
            ++index;
            continue;
        }
        entries_.erase(entries_.begin() +
                       static_cast<std::ptrdiff_t>(index));
        ++removed;
    }
    return removed;
}

void ConntrackTable::clear() noexcept {
    entries_.clear();
    next_id_ = 1U;
}

std::optional<ConntrackEntryInfo> ConntrackTable::entry(
    std::uint64_t id) const {
    for (const Connection& current : entries_) {
        if (current.id != id) {
            continue;
        }
        ConntrackEntryInfo info;
        info.id = current.id;
        info.protocol = current.protocol;
        info.internal_endpoint = current.internal_endpoint;
        info.external_endpoint = current.external_endpoint;
        info.translated_local_endpoint = current.translated_local_endpoint;
        info.state = current.state;
        info.internal_initiator = current.internal_initiator;
        info.related_icmp_seen = current.related_icmp_seen;
        info.wscale_internal_seen = current.internal_track.wscale_seen;
        info.wscale_external_seen = current.external_track.wscale_seen;
        info.wscale_negotiated = current.internal_track.wscale_seen &&
                                 current.external_track.wscale_seen;
        info.wscale_internal = current.internal_track.wscale;
        info.wscale_external = current.external_track.wscale;
        info.highest_end_internal = current.internal_track.highest_end;
        info.highest_end_external = current.external_track.highest_end;
        info.max_window_internal = current.internal_track.max_window;
        info.max_window_external = current.external_track.max_window;
        info.created_ms = current.created_ms;
        info.last_seen_ms = current.last_seen_ms;
        info.expires_at_ms = current.expires_at_ms;
        return info;
    }
    return std::nullopt;
}

std::vector<ConntrackEntryInfo> ConntrackTable::entries() const {
    std::vector<ConntrackEntryInfo> result;
    result.reserve(entries_.size());
    for (const Connection& current : entries_) {
        ConntrackEntryInfo info;
        info.id = current.id;
        info.protocol = current.protocol;
        info.internal_endpoint = current.internal_endpoint;
        info.external_endpoint = current.external_endpoint;
        info.translated_local_endpoint = current.translated_local_endpoint;
        info.state = current.state;
        info.internal_initiator = current.internal_initiator;
        info.related_icmp_seen = current.related_icmp_seen;
        info.wscale_internal_seen = current.internal_track.wscale_seen;
        info.wscale_external_seen = current.external_track.wscale_seen;
        info.wscale_negotiated = current.internal_track.wscale_seen &&
                                 current.external_track.wscale_seen;
        info.wscale_internal = current.internal_track.wscale;
        info.wscale_external = current.external_track.wscale;
        info.highest_end_internal = current.internal_track.highest_end;
        info.highest_end_external = current.external_track.highest_end;
        info.max_window_internal = current.internal_track.max_window;
        info.max_window_external = current.external_track.max_window;
        info.created_ms = current.created_ms;
        info.last_seen_ms = current.last_seen_ms;
        info.expires_at_ms = current.expires_at_ms;
        result.push_back(info);
    }
    return result;
}

ProcessResult ConntrackTable::process_packet(ByteView packet,
                                             PacketDirection direction,
                                             std::vector<std::uint8_t>& out) {
    ProcessResult result;
    out.clear();
    (void)expire();

    IpInfo ip;
    const Status status = parse_ipv4(packet, true, ip);
    if (status != Status::Ok) {
        result.status = status;
        return result;
    }
    if (ip.fragmented) {
        result.status = Status::FragmentedPacket;
        return result;
    }

    std::vector<std::uint8_t> working(packet.data,
                                      packet.data + ip.total_length);
    if (ip.protocol == kIpProtocolIcmp) {
        result.status =
            process_icmp(ByteView(working), direction, out, result);
        return result;
    }
    if (ip.protocol != kIpProtocolTcp && ip.protocol != kIpProtocolUdp) {
        result.status = Status::UnsupportedProtocol;
        return result;
    }
    result.status = process_transport(working, direction, result);
    if (result.status == Status::Ok) {
        out = std::move(working);
    }
    return result;
}

Status ConntrackTable::process_transport(
    std::vector<std::uint8_t>& packet, PacketDirection direction,
    ProcessResult& result) {
    IpInfo ip;
    Status status = parse_ipv4(ByteView(packet), true, ip);
    if (status != Status::Ok) {
        return status;
    }
    if (ip.fragmented) {
        return Status::FragmentedPacket;
    }
    if ((ip.protocol == kIpProtocolTcp &&
         ip.transport_length < kTcpMinimumHeaderLength) ||
        (ip.protocol == kIpProtocolUdp &&
         ip.transport_length < kUdpHeaderLength)) {
        return Status::Truncated;
    }

    const std::uint8_t* transport = packet.data() + ip.header_length;
    const ByteView transport_view(transport, ip.transport_length);
    const Endpoint source{
        ip.source, read_be16(transport)};
    const Endpoint destination{
        ip.destination, read_be16(transport + 2U)};

    TcpInfo tcp;
    UdpInfo udp;
    if (ip.protocol == kIpProtocolTcp) {
        status = parse_tcp(transport_view, ip.source, ip.destination, tcp);
    } else {
        status = parse_udp(transport_view, ip.source, ip.destination, udp);
    }
    if (status != Status::Ok) {
        return status;
    }

    Connection* connection = nullptr;
    bool created = false;
    if (direction == PacketDirection::FromInternal) {
        connection = find_outbound(ip.protocol, source, destination);
    } else {
        connection = find_inbound(ip.protocol, source, destination);
    }

    const bool tcp_new = ip.protocol == kIpProtocolTcp && tcp.syn() &&
                         !tcp.ack() && !tcp.rst() && !tcp.fin();
    if (connection != nullptr && connection->state == TcpState::Closed &&
        tcp_new) {
        erase_entry(connection->id);
        connection = nullptr;
    }

    if (connection == nullptr) {
        if (ip.protocol == kIpProtocolTcp && !tcp_new) {
            return Status::NoConnection;
        }
        if (entries_.size() >=
            static_cast<std::size_t>(config_.max_connections)) {
            entries_.erase(
                std::remove_if(entries_.begin(), entries_.end(),
                               [](const Connection& candidate) {
                                   return candidate.state == TcpState::Closed;
                               }),
                entries_.end());
            if (entries_.size() >=
                static_cast<std::size_t>(config_.max_connections)) {
                return Status::CapacityExceeded;
            }
        }

        Connection entry;
        entry.protocol = static_cast<TransportProtocol>(ip.protocol);
        entry.created_ms = now_ms_;
        entry.last_seen_ms = now_ms_;
        entry.state = ip.protocol == kIpProtocolTcp ? TcpState::SynSent
                                                    : TcpState::Established;

        if (direction == PacketDirection::FromInternal) {
            entry.internal_endpoint = source;
            entry.external_endpoint = destination;
            entry.internal_initiator = true;
            status = allocate_snat_endpoint(
                source, ip.protocol, entry.translated_local_endpoint);
            if (status != Status::Ok) {
                return status;
            }
        } else {
            const DnatRule* rule = match_dnat(ip.protocol, destination);
            if (rule == nullptr) {
                return Status::NoConnection;
            }
            entry.internal_endpoint = rule->internal_destination;
            entry.external_endpoint = source;
            entry.translated_local_endpoint = rule->external_service;
            entry.internal_initiator = false;
        }

        entry.expires_at_ms =
            saturating_add(now_ms_, timeout_for(entry));
        const std::uint64_t id = insert_entry(std::move(entry));
        connection = &entries_.back();
        connection->id = id;
        created = true;
    }

    if (!created) {
        if (direction == PacketDirection::FromInternal) {
            if (source != connection->internal_endpoint ||
                destination != connection->external_endpoint) {
                return Status::NoConnection;
            }
        } else {
            if (source != connection->external_endpoint ||
                destination != connection->translated_local_endpoint) {
                return Status::NoConnection;
            }
        }
    }

    const bool sender_internal =
        direction == PacketDirection::FromInternal;
    const bool sender_is_initiator =
        sender_internal == connection->internal_initiator;
    TcpTrack& sender_track = sender_internal
                                 ? connection->internal_track
                                 : connection->external_track;
    TcpTrack& receiver_track = sender_internal
                                   ? connection->external_track
                                   : connection->internal_track;

    if (ip.protocol == kIpProtocolTcp) {
        if (tcp.syn() &&
            (connection->state == TcpState::SynSent ||
             connection->state == TcpState::SynRecv)) {
            if (tcp.window_scale_present) {
                sender_track.wscale =
                    tcp.window_scale > 14U ? 14U : tcp.window_scale;
                sender_track.wscale_seen = true;
            }
        }

        const auto record_segment = [&](const TcpInfo& segment) {
            const bool scale_negotiated =
                sender_track.wscale_seen && receiver_track.wscale_seen;
            const std::uint32_t window =
                scaled_window(segment.window,
                              segment.syn() || !scale_negotiated
                                  ? 0U
                                  : sender_track.wscale);
            if (!sender_track.initialized ||
                window > sender_track.max_window) {
                sender_track.max_window = window;
            }
            const std::uint32_t segment_length =
                static_cast<std::uint32_t>(segment.payload_length) +
                (segment.syn() ? 1U : 0U) +
                (segment.fin() ? 1U : 0U);
            const std::uint32_t end = segment.sequence + segment_length;
            if (!sender_track.initialized ||
                serial_before(sender_track.highest_end, end)) {
                sender_track.highest_end = end;
            }
            sender_track.next_seq = sender_track.highest_end;
            sender_track.last_ack = segment.acknowledgement;
            sender_track.initialized = true;
        };

        const auto validate_window = [&]() -> Status {
            if (!sender_track.initialized || !receiver_track.initialized) {
                return Status::Ok;
            }
            const std::uint32_t receive_window =
                receiver_track.max_window == 0U
                    ? 65535U
                    : receiver_track.max_window;
            const std::uint32_t segment_length =
                static_cast<std::uint32_t>(tcp.payload_length) +
                (tcp.syn() ? 1U : 0U) + (tcp.fin() ? 1U : 0U);
            const std::uint32_t segment_end =
                tcp.sequence + segment_length;
            if (!serial_in_window(tcp.sequence, sender_track.highest_end,
                                  receive_window) ||
                !serial_in_window(segment_end, sender_track.highest_end,
                                  receive_window)) {
                return Status::OutOfWindow;
            }
            if (tcp.ack()) {
                const std::uint32_t acknowledge_window =
                    sender_track.max_window == 0U
                        ? 65535U
                        : sender_track.max_window;
                if (!serial_in_window(tcp.acknowledgement,
                                      receiver_track.highest_end,
                                      acknowledge_window)) {
                    return Status::OutOfWindow;
                }
            }
            return Status::Ok;
        };

        switch (connection->state) {
            case TcpState::SynSent:
                if (tcp.rst()) {
                    connection->state = TcpState::Closed;
                    break;
                }
                if (sender_is_initiator) {
                    if (!(tcp.syn() && !tcp.ack())) {
                        return Status::InvalidTransition;
                    }
                } else {
                    if (tcp.syn() && tcp.ack()) {
                        if (receiver_track.initialized &&
                            tcp.acknowledgement !=
                                receiver_track.next_seq) {
                            return Status::OutOfWindow;
                        }
                        connection->state = TcpState::SynRecv;
                    } else {
                        return Status::InvalidTransition;
                    }
                }
                break;

            case TcpState::SynRecv:
                if (tcp.rst()) {
                    connection->state = TcpState::Closed;
                    break;
                }
                if (sender_is_initiator) {
                    if (tcp.syn() && !tcp.ack()) {
                        break;
                    }
                    if (tcp.ack() && !tcp.syn()) {
                        if (sender_track.initialized &&
                            tcp.acknowledgement !=
                                receiver_track.next_seq) {
                            return Status::OutOfWindow;
                        }
                        connection->state = TcpState::Established;
                    } else {
                        return Status::InvalidTransition;
                    }
                } else if (!(tcp.syn() && tcp.ack())) {
                    return Status::InvalidTransition;
                }
                break;

            case TcpState::Established:
            case TcpState::FinWait:
                if (tcp.syn()) {
                    return Status::InvalidTransition;
                }
                status = validate_window();
                if (status != Status::Ok) {
                    return status;
                }
                if (tcp.rst()) {
                    connection->state = TcpState::Closed;
                } else if (tcp.fin()) {
                    if (sender_internal) {
                        connection->fin_internal = true;
                    } else {
                        connection->fin_external = true;
                    }
                    if (connection->fin_internal &&
                        connection->fin_external) {
                        connection->state = TcpState::TimeWait;
                    } else {
                        connection->state = TcpState::FinWait;
                    }
                }
                break;

            case TcpState::TimeWait:
                if (tcp.syn()) {
                    return Status::InvalidTransition;
                }
                if (tcp.rst()) {
                    connection->state = TcpState::Closed;
                }
                break;

            case TcpState::Closed:
                return Status::InvalidTransition;
        }
        record_segment(tcp);
        if (connection->state == TcpState::Closed) {
            connection->fin_internal = false;
            connection->fin_external = false;
        }
    }

    refresh_timeout(*connection);
    result.connection_id = connection->id;
    result.state = connection->state;

    Endpoint target_source = source;
    Endpoint target_destination = destination;
    if (direction == PacketDirection::FromInternal) {
        target_source = connection->translated_local_endpoint;
        target_destination = connection->external_endpoint;
    } else {
        target_source = connection->external_endpoint;
        target_destination = connection->internal_endpoint;
    }

    result.translated =
        target_source != source || target_destination != destination;
    if (result.translated) {
        if (!adjust_transport_checksum(
                packet.data(), packet.size(), ip.header_length,
                ip.protocol, source, target_source, destination,
                target_destination, true, ip.transport_length)) {
            return Status::InvalidPacket;
        }
        rewrite_endpoint(packet, 0U, ip.header_length, true,
                         target_source);
        rewrite_endpoint(packet, 0U, ip.header_length, false,
                         target_destination);
        recompute_ipv4_checksum(packet, 0U, ip.header_length);
    }

    return Status::Ok;
}

Status ConntrackTable::process_icmp(ByteView packet,
                                    PacketDirection direction,
                                    std::vector<std::uint8_t>& out,
                                    ProcessResult& result) {
    IpInfo outer;
    Status status = parse_ipv4(packet, true, outer);
    if (status != Status::Ok) {
        return status;
    }
    if (outer.fragmented) {
        return Status::FragmentedPacket;
    }
    if (outer.protocol != kIpProtocolIcmp ||
        outer.transport_length < 8U) {
        return Status::InvalidPacket;
    }

    const std::size_t icmp_offset = outer.header_length;
    const ByteView icmp(outer.header_length >= packet.size
                            ? nullptr
                            : packet.data + outer.header_length,
                        outer.transport_length);
    const std::uint8_t icmp_type = icmp.data[0U];
    if (icmp_type != 3U && icmp_type != 11U) {
        return Status::UnsupportedProtocol;
    }
    if (internet_checksum(icmp) != 0U) {
        return Status::InvalidChecksum;
    }

    const std::size_t quoted_offset = icmp_offset + 8U;
    const ByteView quoted(quoted_offset >= packet.size
                              ? nullptr
                              : packet.data + quoted_offset,
                          packet.size - quoted_offset);
    InnerInfo inner;
    status = parse_inner(quoted, inner);
    if (status != Status::Ok) {
        return status;
    }

    Connection* connection = nullptr;
    bool inner_outbound = false;
    for (Connection& candidate : entries_) {
        if (static_cast<std::uint8_t>(candidate.protocol) !=
            inner.protocol) {
            continue;
        }
        const Endpoint inner_source{inner.source, inner.source_port};
        const Endpoint inner_destination{inner.destination,
                                         inner.destination_port};
        const bool wire_outbound =
            inner_source == candidate.translated_local_endpoint &&
            inner_destination == candidate.external_endpoint;
        const bool wire_inbound =
            inner_source == candidate.external_endpoint &&
            inner_destination == candidate.translated_local_endpoint;
        const bool internal_outbound =
            inner_source == candidate.internal_endpoint &&
            inner_destination == candidate.external_endpoint;
        const bool internal_inbound =
            inner_source == candidate.external_endpoint &&
            inner_destination == candidate.internal_endpoint;

        if (direction == PacketDirection::FromExternal) {
            if (wire_outbound || internal_outbound) {
                connection = &candidate;
                inner_outbound = true;
                break;
            }
            if (wire_inbound || internal_inbound) {
                connection = &candidate;
                inner_outbound = false;
                break;
            }
        } else {
            if (wire_inbound || internal_inbound) {
                connection = &candidate;
                inner_outbound = false;
                break;
            }
            if (wire_outbound || internal_outbound) {
                connection = &candidate;
                inner_outbound = true;
                break;
            }
        }
    }
    if (connection == nullptr) {
        return Status::NoConnection;
    }

    std::vector<std::uint8_t> working(packet.data,
                                      packet.data + outer.total_length);
    const Endpoint old_inner_source{inner.source, inner.source_port};
    const Endpoint old_inner_destination{inner.destination,
                                         inner.destination_port};
    Endpoint new_inner_source = old_inner_source;
    Endpoint new_inner_destination = old_inner_destination;

    if (direction == PacketDirection::FromExternal) {
        if (inner_outbound) {
            new_inner_source = connection->internal_endpoint;
            new_inner_destination = connection->external_endpoint;
        } else {
            new_inner_source = connection->external_endpoint;
            new_inner_destination = connection->internal_endpoint;
        }
    } else {
        if (inner_outbound) {
            new_inner_source = connection->translated_local_endpoint;
            new_inner_destination = connection->external_endpoint;
        } else {
            new_inner_source = connection->external_endpoint;
            new_inner_destination =
                connection->translated_local_endpoint;
        }
    }

    bool changed = false;
    if (new_inner_source != old_inner_source ||
        new_inner_destination != old_inner_destination) {
        if (!adjust_transport_checksum(
                working.data(), working.size(),
                quoted_offset + inner.transport_offset, inner.protocol,
                old_inner_source, new_inner_source, old_inner_destination,
                new_inner_destination, false,
                inner.available_transport_length)) {
            return Status::InvalidPacket;
        }
        rewrite_endpoint(working, quoted_offset, quoted_offset + inner.transport_offset,
                         true, new_inner_source);
        rewrite_endpoint(working, quoted_offset,
                         quoted_offset + inner.transport_offset, false,
                         new_inner_destination);
        recompute_ipv4_checksum(working, quoted_offset,
                                inner.ip_header_length);
        changed = true;
    }

    if (direction == PacketDirection::FromExternal) {
        if (outer.destination ==
                connection->translated_local_endpoint.address &&
            outer.destination != connection->internal_endpoint.address) {
            write_address(working.data() + 16U,
                          connection->internal_endpoint.address);
            changed = true;
        }
    } else {
        if (outer.source == connection->internal_endpoint.address &&
            outer.source != connection->translated_local_endpoint.address) {
            write_address(working.data() + 12U,
                          connection->translated_local_endpoint.address);
            changed = true;
        }
    }

    if (changed) {
        recompute_icmp_checksum(working, icmp_offset,
                                outer.transport_length);
        recompute_ipv4_checksum(working, 0U, outer.header_length);
    }

    connection->related_icmp_seen = true;
    refresh_timeout(*connection);
    result.connection_id = connection->id;
    result.state = connection->state;
    result.related = true;
    result.translated =
        new_inner_source != old_inner_source ||
        new_inner_destination != old_inner_destination ||
        (direction == PacketDirection::FromExternal &&
         outer.destination != connection->internal_endpoint.address) ||
        (direction == PacketDirection::FromInternal &&
         outer.source != connection->translated_local_endpoint.address);
    out = std::move(working);
    return Status::Ok;
}

}  // namespace sdn
