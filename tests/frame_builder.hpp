#pragma once

#include "vswitch/guard/guard.hpp"

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace framefactory {

using namespace vswitch::guard;

inline std::array<uint8_t, 6> mac(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e,
                                  uint8_t f) {
    return std::array<uint8_t, 6>{a, b, c, d, e, f};
}

inline std::array<uint8_t, 16> ip6(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e,
                                    uint8_t f, uint8_t g, uint8_t h, uint8_t i, uint8_t j,
                                    uint8_t k, uint8_t l, uint8_t m, uint8_t n, uint8_t o,
                                    uint8_t p) {
    return std::array<uint8_t, 16>{a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p};
}

inline std::array<uint8_t, 16> parse_ipv6(const std::string& text) {
    std::array<uint8_t, 16> result{};
    (void)vswitch::guard::parse_ipv6_address(std::string_view{text}, result);
    return result;
}

struct VlanSpec {
    uint16_t tpid = kEtherTypeVlan;
    uint16_t vid = 0;
    uint8_t pcp = 0;
    bool dei = false;
};

inline void append_be16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
}

inline void append_be32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
}

inline std::vector<uint8_t> build_ethernet(const std::array<uint8_t, 6>& dst_mac,
                                           const std::array<uint8_t, 6>& src_mac,
                                           const std::vector<VlanSpec>& vlans,
                                           uint16_t payload_ethertype,
                                           const std::vector<uint8_t>& l3_payload) {
    std::vector<uint8_t> frame;
    frame.reserve(14 + vlans.size() * 4u + l3_payload.size());
    frame.insert(frame.end(), dst_mac.begin(), dst_mac.end());
    frame.insert(frame.end(), src_mac.begin(), src_mac.end());
    if (vlans.empty()) {
        append_be16(frame, payload_ethertype);
    } else {
        for (size_t index = 0; index < vlans.size(); ++index) {
            const VlanSpec& vlan = vlans[index];
            append_be16(frame, vlan.tpid);
            uint32_t tci_value = (static_cast<uint32_t>(vlan.pcp & 0x07u) << 13) |
                                  (vlan.dei ? 0x1000u : 0u) |
                                  static_cast<uint32_t>(vlan.vid & 0x0FFFu);
            append_be16(frame, static_cast<uint16_t>(tci_value));
        }
        append_be16(frame, payload_ethertype);
    }
    frame.insert(frame.end(), l3_payload.begin(), l3_payload.end());
    return frame;
}

inline std::vector<uint8_t> build_ipv6(const std::array<uint8_t, 16>& src,
                                       const std::array<uint8_t, 16>& dst,
                                       uint8_t hop_limit, uint8_t first_next_header,
                                       const std::vector<uint8_t>& payload,
                                       uint8_t traffic_class = 0,
                                       uint32_t flow_label = 0) {
    std::vector<uint8_t> packet;
    packet.resize(40);
    packet[0] = static_cast<uint8_t>(0x60u | ((traffic_class >> 4) & 0x0Fu));
    packet[1] = static_cast<uint8_t>(((traffic_class & 0x0Fu) << 4) |
                                     ((flow_label >> 16) & 0x0Fu));
    packet[2] = static_cast<uint8_t>((flow_label >> 8) & 0xFFu);
    packet[3] = static_cast<uint8_t>(flow_label & 0xFFu);
    uint16_t payload_length = static_cast<uint16_t>(payload.size() & 0xFFFFu);
    packet[4] = static_cast<uint8_t>((payload_length >> 8) & 0xFFu);
    packet[5] = static_cast<uint8_t>(payload_length & 0xFFu);
    packet[6] = first_next_header;
    packet[7] = hop_limit;
    std::memcpy(packet.data() + 8, src.data(), 16);
    std::memcpy(packet.data() + 24, dst.data(), 16);
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

inline std::vector<uint8_t> build_fragment_header(uint8_t next_header,
                                                  uint16_t fragment_offset_units, bool more,
                                                  uint32_t identification) {
    std::vector<uint8_t> header(8, 0);
    header[0] = next_header;
    header[1] = 0;
    uint16_t fragment_field = static_cast<uint16_t>(
        (static_cast<uint32_t>(fragment_offset_units) << 3) | (more ? 0x0001u : 0x0000u));
    header[2] = static_cast<uint8_t>((fragment_field >> 8) & 0xFFu);
    header[3] = static_cast<uint8_t>(fragment_field & 0xFFu);
    header[4] = static_cast<uint8_t>((identification >> 24) & 0xFFu);
    header[5] = static_cast<uint8_t>((identification >> 16) & 0xFFu);
    header[6] = static_cast<uint8_t>((identification >> 8) & 0xFFu);
    header[7] = static_cast<uint8_t>(identification & 0xFFu);
    return header;
}

inline std::vector<uint8_t> build_eight_byte_extension(uint8_t next_header) {
    std::vector<uint8_t> header(8, 0);
    header[0] = next_header;
    header[1] = 0;
    return header;
}

inline std::vector<uint8_t> chain_extensions(const std::vector<uint8_t>& extension_types,
                                              uint8_t final_next_header,
                                              const std::vector<uint8_t>& upper_payload) {
    std::vector<uint8_t> chained = upper_payload;
    for (size_t index = extension_types.size(); index > 0; --index) {
        uint8_t next_header =
            (index < extension_types.size()) ? extension_types[index] : final_next_header;
        std::vector<uint8_t> header = build_eight_byte_extension(next_header);
        chained.insert(chained.begin(), header.begin(), header.end());
    }
    return chained;
}

struct PioSpec {
    uint8_t prefix_length = 64;
    uint8_t flags = 0xC0;
    uint32_t valid_lifetime = 86400;
    uint32_t preferred_lifetime = 14400;
    std::array<uint8_t, 16> prefix{};
};

struct RdnssSpec {
    uint32_t lifetime = 600;
    std::vector<std::array<uint8_t, 16>> servers;
};

inline std::vector<uint8_t> build_ra(const std::array<uint8_t, 16>& src,
                                     const std::array<uint8_t, 16>& dst,
                                     uint8_t cur_hop_limit, uint8_t flags,
                                     uint16_t router_lifetime,
                                     const std::vector<PioSpec>& prefixes,
                                     const std::vector<RdnssSpec>& rdnss_options,
                                     bool corrupt_checksum = false) {
    std::vector<uint8_t> ra;
    ra.push_back(kIcmp6RouterAdvertisement);
    ra.push_back(0);
    ra.push_back(0);
    ra.push_back(0);
    ra.push_back(cur_hop_limit);
    ra.push_back(flags);
    append_be16(ra, router_lifetime);
    append_be32(ra, 0);
    append_be32(ra, 0);

    for (const PioSpec& pio : prefixes) {
        ra.push_back(kIcmp6OptionPrefixInformation);
        ra.push_back(4);
        ra.push_back(pio.prefix_length);
        ra.push_back(pio.flags);
        append_be32(ra, pio.valid_lifetime);
        append_be32(ra, pio.preferred_lifetime);
        append_be32(ra, 0);
        ra.insert(ra.end(), pio.prefix.begin(), pio.prefix.end());
    }

    for (const RdnssSpec& option : rdnss_options) {
        size_t option_length_bytes = 8u + option.servers.size() * 16u;
        ra.push_back(kIcmp6OptionRdnss);
        ra.push_back(static_cast<uint8_t>((option_length_bytes / 8u) & 0xFFu));
        ra.push_back(0);
        ra.push_back(0);
        append_be32(ra, option.lifetime);
        for (const std::array<uint8_t, 16>& server : option.servers) {
            ra.insert(ra.end(), server.begin(), server.end());
        }
    }

    uint16_t checksum = compute_icmpv6_checksum(src, dst, ra.data(), ra.size());
    ra[2] = static_cast<uint8_t>((checksum >> 8) & 0xFFu);
    ra[3] = static_cast<uint8_t>(checksum & 0xFFu);
    if (corrupt_checksum) {
        ra[2] ^= 0xFFu;
        ra[3] ^= 0xFFu;
    }
    return ra;
}

inline std::vector<uint8_t> build_redirect(const std::array<uint8_t, 16>& src,
                                           const std::array<uint8_t, 16>& dst,
                                           const std::array<uint8_t, 16>& target,
                                           const std::array<uint8_t, 16>& destination,
                                           bool corrupt_checksum = false) {
    std::vector<uint8_t> message;
    message.push_back(kIcmp6Redirect);
    message.push_back(0);
    message.push_back(0);
    message.push_back(0);
    append_be32(message, 0);
    message.insert(message.end(), target.begin(), target.end());
    message.insert(message.end(), destination.begin(), destination.end());
    uint16_t checksum = compute_icmpv6_checksum(src, dst, message.data(), message.size());
    message[2] = static_cast<uint8_t>((checksum >> 8) & 0xFFu);
    message[3] = static_cast<uint8_t>(checksum & 0xFFu);
    if (corrupt_checksum) {
        message[2] ^= 0x01u;
    }
    return message;
}

struct DhcpOptionSpec {
    uint16_t code = 0;
    std::vector<uint8_t> data;
};

inline DhcpOptionSpec server_id_option(const std::vector<uint8_t>& duid) {
    return DhcpOptionSpec{kDhcp6OptionServerId, duid};
}

inline std::vector<uint8_t> build_dhcpv6(uint8_t message_type, uint32_t transaction_id,
                                        const std::vector<DhcpOptionSpec>& options) {
    std::vector<uint8_t> message;
    message.push_back(message_type);
    message.push_back(static_cast<uint8_t>((transaction_id >> 16) & 0xFFu));
    message.push_back(static_cast<uint8_t>((transaction_id >> 8) & 0xFFu));
    message.push_back(static_cast<uint8_t>(transaction_id & 0xFFu));
    for (const DhcpOptionSpec& option : options) {
        append_be16(message, option.code);
        append_be16(message, static_cast<uint16_t>(option.data.size() & 0xFFFFu));
        message.insert(message.end(), option.data.begin(), option.data.end());
    }
    return message;
}

inline std::vector<uint8_t> build_udp(uint16_t source_port, uint16_t destination_port,
                                      const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> udp;
    append_be16(udp, source_port);
    append_be16(udp, destination_port);
    append_be16(udp, static_cast<uint16_t>((8u + payload.size()) & 0xFFFFu));
    append_be16(udp, 0);
    udp.insert(udp.end(), payload.begin(), payload.end());
    return udp;
}

inline std::vector<uint8_t> build_ra_frame(const std::array<uint8_t, 6>& src_mac,
                                          const std::array<uint8_t, 16>& src_ip,
                                          const std::array<uint8_t, 16>& dst_ip,
                                          const std::vector<VlanSpec>& vlans,
                                          uint8_t hop_limit,
                                          const std::vector<PioSpec>& prefixes,
                                          const std::vector<RdnssSpec>& rdnss_options,
                                          bool corrupt_checksum = false) {
    std::vector<uint8_t> ra = build_ra(src_ip, dst_ip, 64, 0, 1800, prefixes, rdnss_options,
                                       corrupt_checksum);
    std::vector<uint8_t> ipv6 = build_ipv6(src_ip, dst_ip, hop_limit, kProtoIcmpv6, ra);
    return build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), src_mac, vlans,
                         kEtherTypeIpv6, ipv6);
}

inline std::vector<uint8_t> authorized_duid() {
    return std::vector<uint8_t>{0x00, 0x01, 0x00, 0x01, 0x2A, 0x3B, 0x4C, 0x5D,
                                0x00, 0x11, 0x22, 0x33};
}

inline GuardPolicy test_policy() {
    GuardPolicy policy;
    policy.max_extension_headers = 8;
    policy.drop_fragment_headers = true;
    VlanPolicy vlan_policy;
    vlan_policy.vlan_id = 100;
    vlan_policy.ra_prefix_whitelist.push_back(Prefix6{parse_ipv6("2001:db8:100::"), 64});
    vlan_policy.ra_prefix_whitelist.push_back(Prefix6{parse_ipv6("fd00:beef:100::"), 64});
    vlan_policy.authorized_rdnss.push_back(parse_ipv6("2001:db8:100::53"));
    vlan_policy.authorized_server_duids.push_back(authorized_duid());
    policy.vlans.push_back(vlan_policy);
    return policy;
}

inline PortContext router_port(uint32_t port_id = 1) {
    return PortContext{port_id, PortTrust::RouterTrusted};
}

inline PortContext host_port(uint32_t port_id = 10) {
    return PortContext{port_id, PortTrust::HostUntrusted};
}

inline PortContext dhcp_server_port(uint32_t port_id = 2) {
    return PortContext{port_id, PortTrust::DhcpServerTrusted};
}

}  // namespace framefactory
