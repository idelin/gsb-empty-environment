#ifndef VPC_GATEWAY_VERIFIER_H
#define VPC_GATEWAY_VERIFIER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vpcgw {

inline constexpr std::size_t kMaxIpv6ExtensionHeaders = 8;
inline constexpr std::size_t kMaxVlanTags = 2;

inline constexpr std::uint16_t kEtherTypeIpv4 = 0x0800;
inline constexpr std::uint16_t kEtherTypeIpv6 = 0x86DD;
inline constexpr std::uint16_t kEtherTypeTransparentEthernet = 0x6558;
inline constexpr std::uint16_t kEtherTypeVlan = 0x8100;
inline constexpr std::uint16_t kEtherTypeQinQ = 0x88A8;

inline constexpr std::uint16_t kGeneveUdpPort = 6081;
inline constexpr std::uint16_t kVxlanUdpPort = 4789;

inline constexpr std::uint16_t kGeneveClassSecurity = 0x0100;
inline constexpr std::uint8_t kGeneveSecurityGroupType = 0x01;
inline constexpr std::uint8_t kGeneveMacAuthType = 0x02;

struct MacAddress {
    std::array<std::uint8_t, 6> bytes{};

    bool operator==(const MacAddress& other) const noexcept {
        return bytes == other.bytes;
    }

    bool operator!=(const MacAddress& other) const noexcept {
        return !(*this == other);
    }

    bool is_unicast_source() const noexcept {
        const bool group_bit = (bytes[0] & 0x01U) != 0U;
        const bool all_zero = bytes[0] == 0U && bytes[1] == 0U &&
                              bytes[2] == 0U && bytes[3] == 0U &&
                              bytes[4] == 0U && bytes[5] == 0U;
        return !group_bit && !all_zero;
    }
};

struct IpAddress {
    enum class Family : std::uint8_t {
        kNone = 0,
        kIpv4 = 1,
        kIpv6 = 2,
    };

    Family family = Family::kNone;
    std::array<std::uint8_t, 16> bytes{};

    static IpAddress v4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                        std::uint8_t d) noexcept;
    static IpAddress v6(const std::array<std::uint8_t, 16>& address) noexcept;

    bool operator==(const IpAddress& other) const noexcept;
    bool operator!=(const IpAddress& other) const noexcept {
        return !(*this == other);
    }
};

struct IpPrefix {
    IpAddress network;
    std::uint8_t prefix_length = 0;

    bool contains(const IpAddress& address) const noexcept;
};

struct GeneveOptionKey {
    std::uint16_t option_class = 0;
    std::uint8_t type = 0;

    bool operator==(const GeneveOptionKey& other) const noexcept {
        return option_class == other.option_class && type == other.type;
    }

    bool operator!=(const GeneveOptionKey& other) const noexcept {
        return !(*this == other);
    }
};

struct GeneveOptionView {
    std::uint16_t option_class = 0;
    std::uint8_t type = 0;
    bool critical = false;
    std::uint8_t length_units = 0;
    const std::uint8_t* value = nullptr;
    std::size_t value_length = 0;
    std::size_t packet_offset = 0;
};

struct VtepBinding {
    IpAddress vtep;
    std::uint32_t vni = 0;
};

struct TenantPolicy {
    std::uint32_t vni = 0;
    std::vector<MacAddress> allowed_source_macs;
    std::vector<IpPrefix> allowed_source_prefixes;
};

struct GatewayConfig {
    std::vector<std::uint16_t> geneve_udp_ports{kGeneveUdpPort};
    std::vector<std::uint16_t> vxlan_udp_ports{kVxlanUdpPort};

    std::vector<GeneveOptionKey> supported_critical_options{
        GeneveOptionKey{kGeneveClassSecurity, kGeneveSecurityGroupType},
        GeneveOptionKey{kGeneveClassSecurity, kGeneveMacAuthType},
    };
    std::vector<GeneveOptionKey> security_label_options{
        GeneveOptionKey{kGeneveClassSecurity, kGeneveSecurityGroupType},
        GeneveOptionKey{kGeneveClassSecurity, kGeneveMacAuthType},
    };

    std::vector<VtepBinding> vtep_bindings;
    std::vector<TenantPolicy> tenants;

    std::vector<IpPrefix> blocked_inner_prefixes{
        IpPrefix{IpAddress::v4(169U, 254U, 0U, 0U), 16U},
        IpPrefix{IpAddress::v6(
                     std::array<std::uint8_t, 16>{
                         0xFEU, 0x80U, 0U, 0U, 0U, 0U, 0U, 0U,
                         0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U}),
                 10U},
    };

    std::vector<std::uint16_t> forbidden_inner_udp_ports{
        kGeneveUdpPort,
        kVxlanUdpPort,
    };

    bool allow_geneve_oam = false;
    bool allow_geneve_native_ip = false;
    bool allow_nested_tunnels = false;
    bool inspect_nested_header_signatures = true;
    bool block_inner_vtep_addresses = true;
};

enum class TunnelType : std::uint8_t {
    kNone = 0,
    kGeneve = 1,
    kVxlan = 2,
};

enum class ErrorCode : std::uint8_t {
    kOk = 0,
    kInvalidConfiguration,
    kTruncatedPacket,
    kUnsupportedEtherType,
    kMalformedEthernet,
    kIpv4Version,
    kIpv4HeaderLength,
    kIpv4TotalLength,
    kIpv4Checksum,
    kIpv4Fragmented,
    kIpv4Protocol,
    kIpv6Version,
    kIpv6PayloadLength,
    kIpv6ExtensionDepth,
    kIpv6Extension,
    kIpv6Fragment,
    kIpv6NextHeader,
    kUdpTruncated,
    kUdpLength,
    kUdpPortNotAllowed,
    kTunnelTruncated,
    kGeneveVersion,
    kGeneveReservedBits,
    kGeneveOamUnsupported,
    kGeneveProtocolType,
    kGeneveOptionLength,
    kGeneveOptionTruncated,
    kGeneveOptionReservedBits,
    kGeneveUnknownCriticalOption,
    kGeneveDuplicateSecurityOption,
    kVxlanFlags,
    kVxlanReservedBits,
    kInvalidVni,
    kVtepVniMismatch,
    kTenantPolicyNotFound,
    kInnerUnsupportedEtherType,
    kInnerSourceMacDenied,
    kInnerSourceIpDenied,
    kBlockedInnerAddress,
    kNestedTunnel,
};

struct VerificationResult {
    ErrorCode error = ErrorCode::kOk;
    std::size_t error_offset = 0;

    TunnelType tunnel_type = TunnelType::kNone;
    std::uint32_t vni = 0;
    IpAddress outer_source;
    IpAddress outer_destination;
    std::uint16_t outer_source_port = 0;
    std::uint16_t outer_destination_port = 0;

    std::uint16_t geneve_protocol_type = 0;
    bool geneve_oam = false;
    bool geneve_critical = false;
    std::vector<GeneveOptionView> geneve_options;

    bool has_inner_ethernet = false;
    MacAddress inner_source_mac;
    IpAddress inner_source;
    IpAddress inner_destination;
    std::uint8_t inner_ip_protocol = 0;
    bool inner_udp = false;
    std::uint16_t inner_source_port = 0;
    std::uint16_t inner_destination_port = 0;

    bool accepted() const noexcept { return error == ErrorCode::kOk; }
};

class GatewayVerifier {
public:
    explicit GatewayVerifier(GatewayConfig config);

    const GatewayConfig& config() const noexcept { return config_; }

    VerificationResult verify(const std::uint8_t* packet,
                              std::size_t packet_length) const;

    VerificationResult verify(
        const std::vector<std::uint8_t>& packet) const {
        return verify(packet.data(), packet.size());
    }

private:
    GatewayConfig config_;
};

VerificationResult verify_packet(const GatewayConfig& config,
                                 const std::uint8_t* packet,
                                 std::size_t packet_length);

const char* error_code_name(ErrorCode error) noexcept;

}  // namespace vpcgw

#endif  // VPC_GATEWAY_VERIFIER_H
