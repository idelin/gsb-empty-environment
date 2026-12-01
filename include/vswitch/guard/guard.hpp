#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vswitch {
namespace guard {

constexpr uint16_t kEtherTypeIpv6 = 0x86DDu;
constexpr uint16_t kEtherTypeVlan = 0x8100u;
constexpr uint16_t kEtherTypeQinQ = 0x88A8u;
constexpr uint16_t kEtherTypeVlanLegacy1 = 0x9100u;
constexpr uint16_t kEtherTypeVlanLegacy2 = 0x9200u;

constexpr uint8_t kProtoHopByHop = 0;
constexpr uint8_t kProtoRouting = 43;
constexpr uint8_t kProtoFragment = 44;
constexpr uint8_t kProtoAh = 51;
constexpr uint8_t kProtoDestOptions = 60;
constexpr uint8_t kProtoUdp = 17;
constexpr uint8_t kProtoIcmpv6 = 58;

constexpr uint8_t kIcmp6RouterSolicitation = 133;
constexpr uint8_t kIcmp6RouterAdvertisement = 134;
constexpr uint8_t kIcmp6NeighborSolicitation = 135;
constexpr uint8_t kIcmp6NeighborAdvertisement = 136;
constexpr uint8_t kIcmp6Redirect = 137;

constexpr uint8_t kIcmp6OptionPrefixInformation = 3;
constexpr uint8_t kIcmp6OptionRdnss = 25;

constexpr uint16_t kDhcp6ClientPort = 546;
constexpr uint16_t kDhcp6ServerPort = 547;
constexpr uint8_t kDhcp6MessageAdvertise = 2;
constexpr uint8_t kDhcp6MessageReply = 7;
constexpr uint8_t kDhcp6MessageReconfigure = 10;
constexpr uint16_t kDhcp6OptionClientId = 1;
constexpr uint16_t kDhcp6OptionServerId = 2;

constexpr uint32_t kDefaultMaxExtensionHeaders = 8;
constexpr uint8_t kRouterAdvertisementHopLimit = 255;

struct FrameView {
    const uint8_t* bytes = nullptr;
    size_t length = 0;
};

enum class Action : uint8_t {
    Permit = 0,
    Deny = 1,
};

enum class Reason : uint16_t {
    Permitted = 0,
    NotIpv6 = 1,
    MalformedFrame = 2,
    FragmentHeaderPresent = 3,
    ExtensionChainTooDeep = 4,
    RaFromUntrustedPort = 5,
    RedirectFromUntrustedPort = 6,
    IcmpHopLimitInvalid = 7,
    IcmpSourceNotLinkLocal = 8,
    IcmpChecksumInvalid = 9,
    VlanPolicyMissing = 10,
    RaPrefixNotWhitelisted = 11,
    RaRdnssNotAuthorized = 12,
    DhcpServerMessageFromUntrustedPort = 13,
    DhcpServerIdMissing = 14,
    DhcpServerIdMismatch = 15,
    DhcpMessageMalformed = 16,
    DhcpPortDirectionInvalid = 17,
};

const char* reason_name(Reason reason) noexcept;

enum class PortTrust : uint8_t {
    HostUntrusted = 0,
    RouterTrusted = 1u << 0,
    DhcpServerTrusted = 1u << 1,
};

inline PortTrust operator|(PortTrust left, PortTrust right) noexcept {
    return static_cast<PortTrust>(static_cast<uint8_t>(left) | static_cast<uint8_t>(right));
}

inline bool port_has_trust(PortTrust trust, PortTrust flag) noexcept {
    return (static_cast<uint8_t>(trust) & static_cast<uint8_t>(flag)) != 0;
}

struct PortContext {
    uint32_t port_id = 0;
    PortTrust trust = PortTrust::HostUntrusted;
};

struct Prefix6 {
    std::array<uint8_t, 16> addr{};
    uint8_t length = 0;

    bool contains(const std::array<uint8_t, 16>& candidate, uint8_t candidate_length) const noexcept;
};

struct VlanPolicy {
    uint16_t vlan_id = 0;
    std::vector<Prefix6> ra_prefix_whitelist;
    std::vector<std::array<uint8_t, 16>> authorized_rdnss;
    std::vector<std::vector<uint8_t>> authorized_server_duids;
};

struct GuardPolicy {
    uint32_t max_extension_headers = kDefaultMaxExtensionHeaders;
    bool drop_fragment_headers = true;
    std::vector<VlanPolicy> vlans;

    const VlanPolicy* find_vlan(uint16_t vlan_id) const noexcept;
    bool prefix_authorized(const std::array<uint8_t, 16>& prefix, uint8_t prefix_length,
                           uint16_t vlan_id) const;
    bool rdnss_authorized(const std::array<uint8_t, 16>& dns_server, uint16_t vlan_id) const;
    bool server_duid_authorized(const std::vector<uint8_t>& duid, uint16_t vlan_id) const;
};

struct VlanTagInfo {
    uint16_t tpid = 0;
    uint16_t tci = 0;
    uint16_t vid = 0;
};

struct ExtensionHeaderInfo {
    uint8_t type = 0;
    size_t offset = 0;
    size_t length = 0;
};

struct PrefixOptionInfo {
    uint8_t prefix_length = 0;
    uint8_t flags = 0;
    uint32_t valid_lifetime = 0;
    uint32_t preferred_lifetime = 0;
    std::array<uint8_t, 16> prefix{};
    size_t option_offset = 0;
};

struct RdnssOptionInfo {
    uint32_t lifetime = 0;
    std::vector<std::array<uint8_t, 16>> servers;
    size_t option_offset = 0;
};

struct RaInfo {
    uint8_t cur_hop_limit = 0;
    uint8_t flags = 0;
    uint16_t router_lifetime = 0;
    uint32_t reachable_time = 0;
    uint32_t retrans_timer = 0;
    uint16_t stored_checksum = 0;
    uint16_t computed_checksum = 0;
    bool checksum_valid = false;
    std::vector<PrefixOptionInfo> prefixes;
    std::vector<RdnssOptionInfo> rdnss;
};

struct RedirectInfo {
    uint16_t stored_checksum = 0;
    uint16_t computed_checksum = 0;
    bool checksum_valid = false;
    std::array<uint8_t, 16> target{};
    std::array<uint8_t, 16> destination{};
};

struct DhcpOptionInfo {
    uint16_t code = 0;
    std::vector<uint8_t> data;
};

struct Dhcpv6Info {
    uint8_t message_type = 0;
    std::array<uint8_t, 3> transaction_id{};
    std::vector<DhcpOptionInfo> options;

    const DhcpOptionInfo* find_option(uint16_t code) const;
};

struct FrameReport {
    bool ethernet_present = false;
    bool is_ipv6 = false;
    bool well_formed = false;
    Reason parse_reason = Reason::Permitted;
    std::string parse_detail;

    std::array<uint8_t, 6> dst_mac{};
    std::array<uint8_t, 6> src_mac{};
    uint16_t ethertype = 0;

    std::vector<VlanTagInfo> vlan_tags;
    uint16_t effective_vlan = 0;

    uint8_t ip_version = 0;
    uint8_t traffic_class = 0;
    uint32_t flow_label = 0;
    uint16_t ipv6_payload_length = 0;
    uint8_t first_next_header = 0;
    uint8_t hop_limit = 0;
    std::array<uint8_t, 16> ip_src{};
    std::array<uint8_t, 16> ip_dst{};
    size_t ipv6_header_offset = 0;
    size_t ipv6_payload_end = 0;

    std::vector<ExtensionHeaderInfo> extension_headers;
    uint8_t final_next_header = 0;
    size_t upper_layer_offset = 0;

    bool has_fragment_header = false;
    bool fragment_is_atomic = false;
    uint16_t fragment_offset = 0;
    bool fragment_more = false;
    uint32_t fragment_identification = 0;

    bool is_icmpv6 = false;
    uint8_t icmp_type = 0;
    uint8_t icmp_code = 0;
    uint16_t icmp_checksum = 0;
    size_t icmp_offset = 0;
    size_t icmp_length = 0;
    std::optional<RaInfo> ra;
    std::optional<RedirectInfo> redirect;

    bool is_udp = false;
    uint16_t udp_source_port = 0;
    uint16_t udp_destination_port = 0;
    uint16_t udp_length = 0;
    size_t udp_offset = 0;
    std::optional<Dhcpv6Info> dhcpv6;
};

struct Decision {
    Action action = Action::Deny;
    Reason reason = Reason::MalformedFrame;
    std::string detail;
    FrameReport frame;

    bool allowed() const noexcept { return action == Action::Permit; }
};

FrameReport parse_frame(FrameView frame);
Decision inspect_frame(FrameView frame, const PortContext& port, const GuardPolicy& policy);
Decision inspect_frame(const uint8_t* data, size_t length, const PortContext& port,
                       const GuardPolicy& policy);
Decision inspect_frame(const std::vector<uint8_t>& frame, const PortContext& port,
                       const GuardPolicy& policy);

uint16_t compute_icmpv6_checksum(const std::array<uint8_t, 16>& source,
                                 const std::array<uint8_t, 16>& destination,
                                 const uint8_t* message, size_t message_length);

bool is_link_local_ipv6(const std::array<uint8_t, 16>& address) noexcept;
std::string format_ipv6(const std::array<uint8_t, 16>& address);
std::string format_prefix6(const std::array<uint8_t, 16>& address, uint8_t prefix_length);
std::vector<uint8_t> hex_decode(std::string_view text);
std::string hex_encode(const uint8_t* data, size_t length);
bool parse_ipv6_address(std::string_view text, std::array<uint8_t, 16>& address) noexcept;

}  // namespace guard
}  // namespace vswitch
