#include "vpc_gateway/verifier.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace vpcgw {
namespace {

constexpr std::uint8_t kIpv4ProtocolUdp = 17U;
constexpr std::uint8_t kIpv6HopByHop = 0U;
constexpr std::uint8_t kIpv6Routing = 43U;
constexpr std::uint8_t kIpv6Fragment = 44U;
constexpr std::uint8_t kIpv6Esp = 50U;
constexpr std::uint8_t kIpv6Ah = 51U;
constexpr std::uint8_t kIpv6NoNextHeader = 59U;
constexpr std::uint8_t kIpv6DestinationOptions = 60U;
constexpr std::uint8_t kIpv6Mobility = 135U;

constexpr std::uint16_t kIpv4FlagMoreFragments = 0x2000U;
constexpr std::uint16_t kIpv4FragmentOffsetMask = 0x1FFFU;

constexpr std::uint8_t kVxlanFlagI = 0x08U;

std::uint16_t read_u16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t read_u24(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16U) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           static_cast<std::uint32_t>(data[2]);
}

bool contains_value(const std::vector<std::uint16_t>& values,
                    std::uint16_t value) noexcept {
    for (const std::uint16_t candidate : values) {
        if (candidate == value) {
            return true;
        }
    }
    return false;
}

bool contains_key(const std::vector<GeneveOptionKey>& keys,
                  const GeneveOptionKey& key) noexcept {
    for (const GeneveOptionKey& candidate : keys) {
        if (candidate == key) {
            return true;
        }
    }
    return false;
}

bool contains_mac(const std::vector<MacAddress>& values,
                  const MacAddress& value) noexcept {
    for (const MacAddress& candidate : values) {
        if (candidate == value) {
            return true;
        }
    }
    return false;
}

bool is_encapsulation_protocol(std::uint8_t protocol) noexcept {
    switch (protocol) {
        case 4U:
        case 41U:
        case 47U:
        case 94U:
        case 97U:
            return true;
        default:
            return false;
    }
}

struct EthernetView {
    MacAddress source_mac;
    MacAddress destination_mac;
    std::uint16_t ether_type = 0;
    std::size_t payload_offset = 0;
};

struct IpView {
    IpAddress source;
    IpAddress destination;
    std::uint8_t protocol = 0;
    std::size_t l4_offset = 0;
    std::size_t l4_length = 0;
};

struct UdpView {
    std::uint16_t source_port = 0;
    std::uint16_t destination_port = 0;
    std::size_t payload_offset = 0;
    std::size_t payload_length = 0;
};

struct TunnelPayloadView {
    bool has_inner_ethernet = false;
    std::size_t payload_offset = 0;
    std::size_t payload_end = 0;
};

class VerifierImpl {
public:
    VerifierImpl(const GatewayConfig& config, const std::uint8_t* packet,
                 std::size_t packet_length)
        : config_(config), packet_(packet), packet_length_(packet_length) {}

    VerificationResult run() {
        if (!validate_config()) {
            return fail(ErrorCode::kInvalidConfiguration, 0U);
        }
        if (packet_ == nullptr || packet_length_ == 0U) {
            return fail(ErrorCode::kTruncatedPacket, 0U);
        }

        EthernetView outer_ethernet;
        if (!parse_ethernet(0U, packet_length_, outer_ethernet)) {
            return result_;
        }

        IpView outer_ip;
        bool outer_parsed = false;
        switch (outer_ethernet.ether_type) {
            case kEtherTypeIpv4:
                outer_parsed = parse_ipv4(outer_ethernet.payload_offset,
                                          packet_length_, outer_ip);
                break;
            case kEtherTypeIpv6:
                outer_parsed = parse_ipv6(outer_ethernet.payload_offset,
                                          packet_length_, true, outer_ip);
                break;
            default:
                return fail(ErrorCode::kUnsupportedEtherType,
                            outer_ethernet.payload_offset - 2U);
        }
        if (!outer_parsed) {
            return result_;
        }

        result_.outer_source = outer_ip.source;
        result_.outer_destination = outer_ip.destination;

        if (outer_ethernet.ether_type == kEtherTypeIpv4 &&
            outer_ip.protocol != kIpv4ProtocolUdp) {
            return fail(ErrorCode::kIpv4Protocol, outer_ip.l4_offset - 1U);
        }

        UdpView outer_udp;
        if (!parse_udp(outer_ip.l4_offset, outer_ip.l4_length, true,
                       outer_udp)) {
            return result_;
        }
        result_.outer_source_port = outer_udp.source_port;
        result_.outer_destination_port = outer_udp.destination_port;

        const bool is_geneve =
            contains_value(config_.geneve_udp_ports,
                           outer_udp.destination_port);
        const bool is_vxlan =
            contains_value(config_.vxlan_udp_ports,
                           outer_udp.destination_port);
        if (!is_geneve && !is_vxlan) {
            return fail(ErrorCode::kUdpPortNotAllowed,
                        outer_ip.l4_offset + 2U);
        }

        TunnelPayloadView tunnel_payload;
        if (is_geneve) {
            result_.tunnel_type = TunnelType::kGeneve;
            if (!parse_geneve(outer_udp.payload_offset,
                              outer_udp.payload_length, tunnel_payload)) {
                return result_;
            }
        } else {
            result_.tunnel_type = TunnelType::kVxlan;
            if (!parse_vxlan(outer_udp.payload_offset,
                             outer_udp.payload_length, tunnel_payload)) {
                return result_;
            }
        }

        if (result_.vni == 0U) {
            return fail(ErrorCode::kInvalidVni, outer_udp.payload_offset + 4U);
        }
        if (!validate_vtep_and_find_tenant()) {
            return result_;
        }
        if (!validate_inner_packet(tunnel_payload)) {
            return result_;
        }
        return result_;
    }

private:
    const GatewayConfig& config_;
    const std::uint8_t* packet_;
    std::size_t packet_length_;
    VerificationResult result_;
    const TenantPolicy* tenant_ = nullptr;

    VerificationResult fail(ErrorCode error, std::size_t offset) {
        if (result_.error == ErrorCode::kOk) {
            result_.error = error;
            result_.error_offset = offset;
        }
        return result_;
    }

    bool validate_config() const {
        for (const std::uint16_t port : config_.geneve_udp_ports) {
            if (port == 0U ||
                contains_value(config_.vxlan_udp_ports, port)) {
                return false;
            }
        }
        for (const std::uint16_t port : config_.vxlan_udp_ports) {
            if (port == 0U) {
                return false;
            }
        }
        for (const IpPrefix& prefix : config_.blocked_inner_prefixes) {
            if (!valid_prefix(prefix)) {
                return false;
            }
        }
        for (std::size_t i = 0U; i < config_.tenants.size(); ++i) {
            const TenantPolicy& tenant = config_.tenants[i];
            if (tenant.vni == 0U) {
                return false;
            }
            for (const IpPrefix& prefix : tenant.allowed_source_prefixes) {
                if (!valid_prefix(prefix)) {
                    return false;
                }
            }
            for (std::size_t j = i + 1U; j < config_.tenants.size(); ++j) {
                if (config_.tenants[j].vni == tenant.vni) {
                    return false;
                }
            }
        }
        for (const VtepBinding& binding : config_.vtep_bindings) {
            if (binding.vtep.family == IpAddress::Family::kNone ||
                binding.vni == 0U) {
                return false;
            }
        }
        return true;
    }

    static bool valid_prefix(const IpPrefix& prefix) noexcept {
        switch (prefix.network.family) {
            case IpAddress::Family::kIpv4:
                return prefix.prefix_length <= 32U;
            case IpAddress::Family::kIpv6:
                return prefix.prefix_length <= 128U;
            case IpAddress::Family::kNone:
            default:
                return false;
        }
    }

    bool parse_ethernet(std::size_t begin, std::size_t end,
                        EthernetView& view) {
        if (end < begin || end - begin < 14U) {
            fail(ErrorCode::kTruncatedPacket, begin);
            return false;
        }

        for (std::size_t i = 0U; i < 6U; ++i) {
            view.destination_mac.bytes[i] = packet_[begin + i];
            view.source_mac.bytes[i] = packet_[begin + 6U + i];
        }

        std::size_t offset = begin + 12U;
        std::uint16_t ether_type = read_u16(packet_ + offset);
        offset += 2U;

        std::size_t vlan_count = 0U;
        while (ether_type == kEtherTypeVlan || ether_type == kEtherTypeQinQ) {
            if (vlan_count >= kMaxVlanTags || end - offset < 4U) {
                fail(ErrorCode::kMalformedEthernet, offset);
                return false;
            }
            ether_type = read_u16(packet_ + offset + 2U);
            offset += 4U;
            ++vlan_count;
        }

        view.ether_type = ether_type;
        view.payload_offset = offset;
        return true;
    }

    bool parse_ipv4(std::size_t begin, std::size_t limit, IpView& view) {
        if (limit < begin || limit - begin < 20U) {
            fail(ErrorCode::kTruncatedPacket, begin);
            return false;
        }

        const std::uint8_t version_ihl = packet_[begin];
        const std::uint8_t version =
            static_cast<std::uint8_t>(version_ihl >> 4U);
        const std::size_t header_length =
            static_cast<std::size_t>(version_ihl & 0x0FU) * 4U;
        if (version != 4U) {
            fail(ErrorCode::kIpv4Version, begin);
            return false;
        }
        if (header_length < 20U || header_length > limit - begin) {
            fail(ErrorCode::kIpv4HeaderLength, begin);
            return false;
        }

        const std::uint16_t total_length = read_u16(packet_ + begin + 2U);
        if (total_length < header_length ||
            static_cast<std::size_t>(total_length) > limit - begin) {
            fail(ErrorCode::kIpv4TotalLength, begin + 2U);
            return false;
        }

        const std::uint16_t fragment_field =
            read_u16(packet_ + begin + 6U);
        if ((fragment_field & kIpv4FlagMoreFragments) != 0U ||
            (fragment_field & kIpv4FragmentOffsetMask) != 0U) {
            fail(ErrorCode::kIpv4Fragmented, begin + 6U);
            return false;
        }

        std::uint32_t checksum = 0U;
        for (std::size_t i = 0U; i < header_length; i += 2U) {
            checksum += read_u16(packet_ + begin + i);
            checksum = (checksum & 0xFFFFU) + (checksum >> 16U);
        }
        checksum = (checksum & 0xFFFFU) + (checksum >> 16U);
        if (checksum != 0xFFFFU) {
            fail(ErrorCode::kIpv4Checksum, begin + 10U);
            return false;
        }

        view.source.family = IpAddress::Family::kIpv4;
        view.destination.family = IpAddress::Family::kIpv4;
        for (std::size_t i = 0U; i < 4U; ++i) {
            view.source.bytes[i] = packet_[begin + 12U + i];
            view.destination.bytes[i] = packet_[begin + 16U + i];
        }
        view.protocol = packet_[begin + 9U];
        view.l4_offset = begin + header_length;
        view.l4_length = static_cast<std::size_t>(total_length) -
                         header_length;
        return true;
    }

    bool parse_ipv6(std::size_t begin, std::size_t limit, bool require_udp,
                    IpView& view) {
        if (limit < begin || limit - begin < 40U) {
            fail(ErrorCode::kTruncatedPacket, begin);
            return false;
        }
        if ((packet_[begin] >> 4U) != 6U) {
            fail(ErrorCode::kIpv6Version, begin);
            return false;
        }

        const std::uint16_t payload_length = read_u16(packet_ + begin + 4U);
        const std::size_t packet_end =
            begin + 40U + static_cast<std::size_t>(payload_length);
        if (packet_end > limit) {
            fail(ErrorCode::kIpv6PayloadLength, begin + 4U);
            return false;
        }

        view.source.family = IpAddress::Family::kIpv6;
        view.destination.family = IpAddress::Family::kIpv6;
        for (std::size_t i = 0U; i < 16U; ++i) {
            view.source.bytes[i] = packet_[begin + 8U + i];
            view.destination.bytes[i] = packet_[begin + 24U + i];
        }

        std::uint8_t next_header = packet_[begin + 6U];
        std::size_t cursor = begin + 40U;
        std::size_t extension_count = 0U;

        while (true) {
            if (next_header == kIpv4ProtocolUdp) {
                view.protocol = kIpv4ProtocolUdp;
                view.l4_offset = cursor;
                view.l4_length = packet_end - cursor;
                return true;
            }

            const bool is_extension =
                next_header == kIpv6HopByHop ||
                next_header == kIpv6Routing ||
                next_header == kIpv6Fragment ||
                next_header == kIpv6Ah ||
                next_header == kIpv6DestinationOptions ||
                next_header == kIpv6Mobility;
            if (!is_extension) {
                if (next_header == kIpv6Esp ||
                    next_header == kIpv6NoNextHeader ||
                    require_udp) {
                    fail(ErrorCode::kIpv6NextHeader, cursor);
                    return false;
                }
                view.protocol = next_header;
                view.l4_offset = cursor;
                view.l4_length = packet_end - cursor;
                return true;
            }

            if (extension_count >= kMaxIpv6ExtensionHeaders) {
                fail(ErrorCode::kIpv6ExtensionDepth, cursor);
                return false;
            }
            if (next_header == kIpv6HopByHop && extension_count != 0U) {
                fail(ErrorCode::kIpv6Extension, cursor);
                return false;
            }
            if (next_header == kIpv6Fragment) {
                fail(ErrorCode::kIpv6Fragment, cursor);
                return false;
            }
            if (packet_end - cursor < 2U) {
                fail(ErrorCode::kIpv6Extension, cursor);
                return false;
            }

            std::size_t extension_length = 0U;
            if (next_header == kIpv6Ah) {
                extension_length =
                    (static_cast<std::size_t>(packet_[cursor + 1U]) + 2U) *
                    4U;
                if (extension_length < 8U) {
                    fail(ErrorCode::kIpv6Extension, cursor);
                    return false;
                }
            } else {
                extension_length =
                    (static_cast<std::size_t>(packet_[cursor + 1U]) + 1U) *
                    8U;
            }
            if (extension_length > packet_end - cursor) {
                fail(ErrorCode::kIpv6Extension, cursor);
                return false;
            }

            next_header = packet_[cursor];
            cursor += extension_length;
            ++extension_count;
        }
    }

    bool parse_udp(std::size_t begin, std::size_t length, bool require_exact,
                   UdpView& view) {
        if (length < 8U) {
            fail(ErrorCode::kUdpTruncated, begin);
            return false;
        }
        const std::uint16_t udp_length = read_u16(packet_ + begin + 4U);
        if (udp_length < 8U ||
            static_cast<std::size_t>(udp_length) > length ||
            (require_exact && static_cast<std::size_t>(udp_length) != length)) {
            fail(ErrorCode::kUdpLength, begin + 4U);
            return false;
        }

        view.source_port = read_u16(packet_ + begin);
        view.destination_port = read_u16(packet_ + begin + 2U);
        view.payload_offset = begin + 8U;
        view.payload_length = static_cast<std::size_t>(udp_length) - 8U;
        return true;
    }

    bool parse_geneve(std::size_t begin, std::size_t length,
                      TunnelPayloadView& payload) {
        if (length < 8U) {
            fail(ErrorCode::kTunnelTruncated, begin);
            return false;
        }
        const std::uint8_t first = packet_[begin];
        const std::uint8_t second = packet_[begin + 1U];
        const std::uint8_t version = static_cast<std::uint8_t>(first >> 6U);
        const bool oam = (first & 0x20U) != 0U;
        const bool critical = (first & 0x10U) != 0U;

        if (version != 0U) {
            fail(ErrorCode::kGeneveVersion, begin);
            return false;
        }
        if ((first & 0x0FU) != 0U || (second & 0xC0U) != 0U) {
            fail(ErrorCode::kGeneveReservedBits, begin);
            return false;
        }
        if (oam && !config_.allow_geneve_oam) {
            fail(ErrorCode::kGeneveOamUnsupported, begin);
            return false;
        }
        if (packet_[begin + 7U] != 0U) {
            fail(ErrorCode::kGeneveReservedBits, begin + 7U);
            return false;
        }

        const std::uint8_t option_length_units =
            static_cast<std::uint8_t>(second & 0x3FU);
        const std::size_t option_bytes =
            static_cast<std::size_t>(option_length_units) * 4U;
        if (option_bytes > length - 8U) {
            fail(ErrorCode::kGeneveOptionTruncated, begin + 1U);
            return false;
        }

        result_.geneve_oam = oam;
        result_.geneve_critical = critical;
        result_.geneve_protocol_type = read_u16(packet_ + begin + 2U);
        result_.vni = read_u24(packet_ + begin + 4U);

        const std::size_t options_begin = begin + 8U;
        const std::size_t options_end = options_begin + option_bytes;
        std::size_t cursor = options_begin;
        while (cursor < options_end) {
            if (options_end - cursor < 4U) {
                fail(ErrorCode::kGeneveOptionTruncated, cursor);
                return false;
            }
            const std::uint8_t length_byte = packet_[cursor + 3U];
            if ((length_byte & 0xE0U) != 0U) {
                fail(ErrorCode::kGeneveOptionReservedBits, cursor + 3U);
                return false;
            }

            const std::uint8_t raw_type = packet_[cursor + 2U];
            const std::uint8_t type =
                static_cast<std::uint8_t>(raw_type & 0x7FU);
            const bool option_critical = (raw_type & 0x80U) != 0U;
            const std::uint8_t value_units =
                static_cast<std::uint8_t>(length_byte & 0x1FU);
            const std::size_t value_length =
                static_cast<std::size_t>(value_units) * 4U;
            if (value_length > options_end - cursor - 4U) {
                fail(ErrorCode::kGeneveOptionTruncated, cursor);
                return false;
            }

            const GeneveOptionKey key{
                read_u16(packet_ + cursor), type};
            if (contains_key(config_.security_label_options, key)) {
                for (const GeneveOptionView& previous :
                     result_.geneve_options) {
                    if (previous.option_class == key.option_class &&
                        previous.type == key.type) {
                        fail(ErrorCode::kGeneveDuplicateSecurityOption,
                             cursor);
                        return false;
                    }
                }
            }

            const bool supported =
                contains_key(config_.supported_critical_options, key) ||
                contains_key(config_.security_label_options, key);
            if (option_critical && !supported) {
                fail(ErrorCode::kGeneveUnknownCriticalOption, cursor);
                return false;
            }

            GeneveOptionView option;
            option.option_class = key.option_class;
            option.type = key.type;
            option.critical = option_critical;
            option.length_units = value_units;
            option.value = packet_ + cursor + 4U;
            option.value_length = value_length;
            option.packet_offset = cursor;
            result_.geneve_options.push_back(option);

            cursor += 4U + value_length;
        }

        const std::uint16_t protocol_type = result_.geneve_protocol_type;
        if (protocol_type == kEtherTypeTransparentEthernet) {
            payload.has_inner_ethernet = true;
        } else if (protocol_type == kEtherTypeIpv4 ||
                   protocol_type == kEtherTypeIpv6) {
            if (!config_.allow_geneve_native_ip) {
                fail(ErrorCode::kGeneveProtocolType, begin + 2U);
                return false;
            }
            payload.has_inner_ethernet = false;
        } else {
            fail(ErrorCode::kGeneveProtocolType, begin + 2U);
            return false;
        }
        payload.payload_offset = options_end;
        payload.payload_end = begin + length;
        return true;
    }

    bool parse_vxlan(std::size_t begin, std::size_t length,
                     TunnelPayloadView& payload) {
        if (length < 8U) {
            fail(ErrorCode::kTunnelTruncated, begin);
            return false;
        }
        if (packet_[begin] != kVxlanFlagI) {
            fail(ErrorCode::kVxlanFlags, begin);
            return false;
        }
        if (packet_[begin + 1U] != 0U || packet_[begin + 2U] != 0U ||
            packet_[begin + 3U] != 0U || packet_[begin + 7U] != 0U) {
            fail(ErrorCode::kVxlanReservedBits, begin + 1U);
            return false;
        }

        result_.vni = read_u24(packet_ + begin + 4U);
        payload.has_inner_ethernet = true;
        payload.payload_offset = begin + 8U;
        payload.payload_end = begin + length;
        return true;
    }

    bool validate_vtep_and_find_tenant() {
        bool binding_found = false;
        for (const VtepBinding& binding : config_.vtep_bindings) {
            if (binding.vni == result_.vni &&
                binding.vtep == result_.outer_source) {
                binding_found = true;
                break;
            }
        }
        if (!binding_found) {
            fail(ErrorCode::kVtepVniMismatch, 0U);
            return false;
        }

        for (const TenantPolicy& tenant : config_.tenants) {
            if (tenant.vni == result_.vni) {
                tenant_ = &tenant;
                break;
            }
        }
        if (tenant_ == nullptr) {
            fail(ErrorCode::kTenantPolicyNotFound, 0U);
            return false;
        }
        return true;
    }

    bool validate_inner_packet(const TunnelPayloadView& payload) {
        if (payload.payload_offset > payload.payload_end ||
            payload.payload_offset > packet_length_) {
            fail(ErrorCode::kTruncatedPacket, payload.payload_offset);
            return false;
        }

        IpView inner_ip;
        if (payload.has_inner_ethernet) {
            EthernetView inner_ethernet;
            if (!parse_ethernet(payload.payload_offset, payload.payload_end,
                                inner_ethernet)) {
                return false;
            }
            result_.has_inner_ethernet = true;
            result_.inner_source_mac = inner_ethernet.source_mac;

            if (inner_ethernet.ether_type == kEtherTypeIpv4) {
                if (!parse_ipv4(inner_ethernet.payload_offset,
                                payload.payload_end, inner_ip)) {
                    return false;
                }
            } else if (inner_ethernet.ether_type == kEtherTypeIpv6) {
                if (!parse_ipv6(inner_ethernet.payload_offset,
                                payload.payload_end, false, inner_ip)) {
                    return false;
                }
            } else {
                fail(ErrorCode::kInnerUnsupportedEtherType,
                     inner_ethernet.payload_offset - 2U);
                return false;
            }
        } else {
            const std::uint16_t protocol_type = result_.geneve_protocol_type;
            if (protocol_type == kEtherTypeIpv4) {
                if (!parse_ipv4(payload.payload_offset, payload.payload_end,
                                inner_ip)) {
                    return false;
                }
            } else if (protocol_type == kEtherTypeIpv6) {
                if (!parse_ipv6(payload.payload_offset, payload.payload_end,
                                false, inner_ip)) {
                    return false;
                }
            } else {
                fail(ErrorCode::kGeneveProtocolType,
                     payload.payload_offset - 6U);
                return false;
            }
        }

        result_.inner_source = inner_ip.source;
        result_.inner_destination = inner_ip.destination;
        result_.inner_ip_protocol = inner_ip.protocol;

        if (inner_source_ip_denied(inner_ip)) {
            return false;
        }
        if (result_.has_inner_ethernet &&
            inner_source_mac_denied(result_.inner_source_mac)) {
            return false;
        }
        if (!nested_tunnel_denied(inner_ip)) {
            return false;
        }
        return true;
    }

    bool inner_source_ip_denied(const IpView& ip) {
        if (is_blocked_inner_address(ip.source) ||
            is_blocked_inner_address(ip.destination)) {
            fail(ErrorCode::kBlockedInnerAddress, ip.l4_offset);
            return true;
        }

        for (const IpPrefix& prefix : tenant_->allowed_source_prefixes) {
            if (prefix.contains(ip.source)) {
                return false;
            }
        }
        fail(ErrorCode::kInnerSourceIpDenied, ip.l4_offset);
        return true;
    }

    bool inner_source_mac_denied(const MacAddress& mac) {
        if (!mac.is_unicast_source() ||
            !contains_mac(tenant_->allowed_source_macs, mac)) {
            fail(ErrorCode::kInnerSourceMacDenied, 0U);
            return true;
        }
        return false;
    }

    bool is_blocked_inner_address(const IpAddress& address) const {
        for (const IpPrefix& prefix : config_.blocked_inner_prefixes) {
            if (prefix.contains(address)) {
                return true;
            }
        }
        if (config_.block_inner_vtep_addresses) {
            for (const VtepBinding& binding : config_.vtep_bindings) {
                if (binding.vtep == address) {
                    return true;
                }
            }
        }
        return false;
    }

    bool is_forbidden_inner_udp_port(std::uint16_t port) const {
        return contains_value(config_.forbidden_inner_udp_ports, port) ||
               contains_value(config_.geneve_udp_ports, port) ||
               contains_value(config_.vxlan_udp_ports, port);
    }

    bool udp_payload_looks_like_vxlan(const UdpView& udp) const {
        if (udp.payload_length < 8U) {
            return false;
        }
        const std::uint8_t* payload = packet_ + udp.payload_offset;
        return payload[0] == kVxlanFlagI && payload[1] == 0U &&
               payload[2] == 0U && payload[3] == 0U &&
               payload[7] == 0U && read_u24(payload + 4U) != 0U;
    }

    bool udp_payload_looks_like_geneve(const UdpView& udp) const {
        if (udp.payload_length < 8U) {
            return false;
        }
        const std::uint8_t* payload = packet_ + udp.payload_offset;
        const std::uint32_t version =
            static_cast<std::uint32_t>(payload[0] >> 6U);
        const std::uint16_t protocol_type = read_u16(payload + 2U);
        if (version != 0U || (payload[0] & 0x0FU) != 0U ||
            (payload[1] & 0xC0U) != 0U || payload[7] != 0U ||
            read_u24(payload + 4U) == 0U ||
            (protocol_type != kEtherTypeTransparentEthernet &&
             protocol_type != kEtherTypeIpv4 &&
             protocol_type != kEtherTypeIpv6)) {
            return false;
        }

        const std::size_t option_bytes =
            static_cast<std::size_t>(payload[1] & 0x3FU) * 4U;
        if (option_bytes > udp.payload_length - 8U) {
            return false;
        }
        const std::size_t options_end = 8U + option_bytes;
        std::size_t cursor = 8U;
        while (cursor < options_end) {
            if (options_end - cursor < 4U) {
                return false;
            }
            const std::uint8_t length_byte = payload[cursor + 3U];
            if ((length_byte & 0xE0U) != 0U) {
                return false;
            }
            const std::size_t value_length =
                static_cast<std::size_t>(length_byte & 0x1FU) * 4U;
            if (value_length > options_end - cursor - 4U) {
                return false;
            }
            cursor += 4U + value_length;
        }
        return true;
    }

    bool nested_tunnel_denied(const IpView& inner_ip) {
        UdpView inner_udp;
        const bool is_udp = inner_ip.protocol == kIpv4ProtocolUdp;
        if (is_udp) {
            if (!parse_udp(inner_ip.l4_offset, inner_ip.l4_length, true,
                           inner_udp)) {
                return false;
            }
            result_.inner_udp = true;
            result_.inner_source_port = inner_udp.source_port;
            result_.inner_destination_port = inner_udp.destination_port;
        }

        if (config_.allow_nested_tunnels) {
            return true;
        }
        if (is_encapsulation_protocol(inner_ip.protocol)) {
            fail(ErrorCode::kNestedTunnel, inner_ip.l4_offset);
            return false;
        }
        if (!is_udp) {
            return true;
        }

        if (is_forbidden_inner_udp_port(inner_udp.source_port) ||
            is_forbidden_inner_udp_port(inner_udp.destination_port)) {
            fail(ErrorCode::kNestedTunnel, inner_ip.l4_offset + 2U);
            return false;
        }
        if (config_.inspect_nested_header_signatures &&
            (udp_payload_looks_like_vxlan(inner_udp) ||
             udp_payload_looks_like_geneve(inner_udp))) {
            fail(ErrorCode::kNestedTunnel, inner_udp.payload_offset);
            return false;
        }
        return true;
    }
};

}

IpAddress IpAddress::v4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                        std::uint8_t d) noexcept {
    IpAddress address;
    address.family = Family::kIpv4;
    address.bytes[0] = a;
    address.bytes[1] = b;
    address.bytes[2] = c;
    address.bytes[3] = d;
    return address;
}

IpAddress IpAddress::v6(
    const std::array<std::uint8_t, 16>& address) noexcept {
    IpAddress result;
    result.family = Family::kIpv6;
    result.bytes = address;
    return result;
}

bool IpAddress::operator==(const IpAddress& other) const noexcept {
    return family == other.family && bytes == other.bytes;
}

bool IpPrefix::contains(const IpAddress& address) const noexcept {
    if (network.family == IpAddress::Family::kNone ||
        network.family != address.family) {
        return false;
    }

    const std::uint8_t maximum =
        network.family == IpAddress::Family::kIpv4 ? 32U : 128U;
    if (prefix_length > maximum) {
        return false;
    }

    const std::size_t full_bytes =
        static_cast<std::size_t>(prefix_length / 8U);
    const std::uint8_t remaining_bits =
        static_cast<std::uint8_t>(prefix_length % 8U);
    for (std::size_t i = 0U; i < full_bytes; ++i) {
        if (network.bytes[i] != address.bytes[i]) {
            return false;
        }
    }
    if (remaining_bits != 0U) {
        const std::uint8_t mask = static_cast<std::uint8_t>(
            0xFFU << (8U - remaining_bits));
        if ((network.bytes[full_bytes] & mask) !=
            (address.bytes[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

GatewayVerifier::GatewayVerifier(GatewayConfig config)
    : config_(std::move(config)) {}

VerificationResult GatewayVerifier::verify(const std::uint8_t* packet,
                                           std::size_t packet_length) const {
    return VerifierImpl(config_, packet, packet_length).run();
}

VerificationResult verify_packet(const GatewayConfig& config,
                                 const std::uint8_t* packet,
                                 std::size_t packet_length) {
    return GatewayVerifier(config).verify(packet, packet_length);
}

const char* error_code_name(ErrorCode error) noexcept {
    switch (error) {
        case ErrorCode::kOk:
            return "ok";
        case ErrorCode::kInvalidConfiguration:
            return "invalid_configuration";
        case ErrorCode::kTruncatedPacket:
            return "truncated_packet";
        case ErrorCode::kUnsupportedEtherType:
            return "unsupported_ether_type";
        case ErrorCode::kMalformedEthernet:
            return "malformed_ethernet";
        case ErrorCode::kIpv4Version:
            return "ipv4_version";
        case ErrorCode::kIpv4HeaderLength:
            return "ipv4_header_length";
        case ErrorCode::kIpv4TotalLength:
            return "ipv4_total_length";
        case ErrorCode::kIpv4Checksum:
            return "ipv4_checksum";
        case ErrorCode::kIpv4Fragmented:
            return "ipv4_fragmented";
        case ErrorCode::kIpv4Protocol:
            return "ipv4_protocol";
        case ErrorCode::kIpv6Version:
            return "ipv6_version";
        case ErrorCode::kIpv6PayloadLength:
            return "ipv6_payload_length";
        case ErrorCode::kIpv6ExtensionDepth:
            return "ipv6_extension_depth";
        case ErrorCode::kIpv6Extension:
            return "ipv6_extension";
        case ErrorCode::kIpv6Fragment:
            return "ipv6_fragment";
        case ErrorCode::kIpv6NextHeader:
            return "ipv6_next_header";
        case ErrorCode::kUdpTruncated:
            return "udp_truncated";
        case ErrorCode::kUdpLength:
            return "udp_length";
        case ErrorCode::kUdpPortNotAllowed:
            return "udp_port_not_allowed";
        case ErrorCode::kTunnelTruncated:
            return "tunnel_truncated";
        case ErrorCode::kGeneveVersion:
            return "geneve_version";
        case ErrorCode::kGeneveReservedBits:
            return "geneve_reserved_bits";
        case ErrorCode::kGeneveOamUnsupported:
            return "geneve_oam_unsupported";
        case ErrorCode::kGeneveProtocolType:
            return "geneve_protocol_type";
        case ErrorCode::kGeneveOptionLength:
            return "geneve_option_length";
        case ErrorCode::kGeneveOptionTruncated:
            return "geneve_option_truncated";
        case ErrorCode::kGeneveOptionReservedBits:
            return "geneve_option_reserved_bits";
        case ErrorCode::kGeneveUnknownCriticalOption:
            return "geneve_unknown_critical_option";
        case ErrorCode::kGeneveDuplicateSecurityOption:
            return "geneve_duplicate_security_option";
        case ErrorCode::kVxlanFlags:
            return "vxlan_flags";
        case ErrorCode::kVxlanReservedBits:
            return "vxlan_reserved_bits";
        case ErrorCode::kInvalidVni:
            return "invalid_vni";
        case ErrorCode::kVtepVniMismatch:
            return "vtep_vni_mismatch";
        case ErrorCode::kTenantPolicyNotFound:
            return "tenant_policy_not_found";
        case ErrorCode::kInnerUnsupportedEtherType:
            return "inner_unsupported_ether_type";
        case ErrorCode::kInnerSourceMacDenied:
            return "inner_source_mac_denied";
        case ErrorCode::kInnerSourceIpDenied:
            return "inner_source_ip_denied";
        case ErrorCode::kBlockedInnerAddress:
            return "blocked_inner_address";
        case ErrorCode::kNestedTunnel:
            return "nested_tunnel";
        default:
            return "unknown_error";
    }
}

}  // namespace vpcgw
