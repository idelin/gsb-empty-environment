#include "vpc_gateway/verifier.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using vpcgw::ErrorCode;
using vpcgw::GatewayConfig;
using vpcgw::GatewayVerifier;
using vpcgw::IpAddress;
using vpcgw::IpPrefix;
using vpcgw::MacAddress;
using vpcgw::TenantPolicy;
using vpcgw::VerificationResult;
using vpcgw::VtepBinding;

constexpr std::uint16_t kTestVni = 100U;
constexpr std::uint16_t kTestVni6 = 300U;
constexpr std::uint16_t kOuterUdpSourcePort = 40000U;

int failures = 0;

void check(bool condition, const std::string& description) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

void expect_error(const VerificationResult& result, ErrorCode expected,
                  const std::string& description) {
    if (result.error != expected) {
        ++failures;
        std::cerr << "FAIL: " << description << " (expected "
                  << vpcgw::error_code_name(expected) << ", got "
                  << vpcgw::error_code_name(result.error) << " at offset "
                  << result.error_offset << ")\n";
    }
}

void append_u8(std::vector<std::uint8_t>& output, std::uint8_t value) {
    output.push_back(value);
}

void append_u16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_bytes(std::vector<std::uint8_t>& output,
                  const std::array<std::uint8_t, 16>& bytes,
                  std::size_t count) {
    for (std::size_t i = 0U; i < count; ++i) {
        output.push_back(bytes[i]);
    }
}

void append_mac(std::vector<std::uint8_t>& output, const MacAddress& mac) {
    for (const std::uint8_t byte : mac.bytes) {
        output.push_back(byte);
    }
}

MacAddress mac(std::uint8_t last) {
    return MacAddress{{0x02U, 0x00U, 0x00U, 0x00U, 0x01U, last}};
}

std::array<std::uint8_t, 16> ipv4_bytes(std::uint8_t a, std::uint8_t b,
                                       std::uint8_t c, std::uint8_t d) {
    return std::array<std::uint8_t, 16>{a, b, c, d, 0U, 0U, 0U, 0U,
                                        0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
}

std::array<std::uint8_t, 16> ipv6_bytes(std::uint8_t prefix,
                                       std::uint8_t last) {
    return std::array<std::uint8_t, 16>{
        0x20U, 0x01U, 0x0DU, 0xB8U, 0x00U, prefix, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, last};
}

std::uint16_t internet_checksum(const std::uint8_t* data,
                                std::size_t length) {
    std::uint32_t sum = 0U;
    for (std::size_t i = 0U; i + 1U < length; i += 2U) {
        sum += static_cast<std::uint32_t>(
            (static_cast<std::uint16_t>(data[i]) << 8U) |
            static_cast<std::uint16_t>(data[i + 1U]));
    }
    while ((sum >> 16U) != 0U) {
        sum = (sum & 0xFFFFU) + (sum >> 16U);
    }
    return static_cast<std::uint16_t>(~sum & 0xFFFFU);
}

void fix_ipv4_checksum(std::vector<std::uint8_t>& packet,
                       std::size_t ip_offset) {
    packet[ip_offset + 10U] = 0U;
    packet[ip_offset + 11U] = 0U;
    const std::uint16_t checksum =
        internet_checksum(packet.data() + ip_offset, 20U);
    packet[ip_offset + 10U] =
        static_cast<std::uint8_t>((checksum >> 8U) & 0xFFU);
    packet[ip_offset + 11U] =
        static_cast<std::uint8_t>(checksum & 0xFFU);
}

void append_ipv4_header(std::vector<std::uint8_t>& output,
                        const std::array<std::uint8_t, 16>& source,
                        const std::array<std::uint8_t, 16>& destination,
                        std::uint8_t protocol, std::size_t payload_length) {
    append_u8(output, 0x45U);
    append_u8(output, 0U);
    append_u16(output,
               static_cast<std::uint16_t>(20U + payload_length));
    append_u16(output, 0x1234U);
    append_u16(output, 0U);
    append_u8(output, 64U);
    append_u8(output, protocol);
    append_u16(output, 0U);
    append_bytes(output, source, 4U);
    append_bytes(output, destination, 4U);
    const std::uint16_t checksum =
        internet_checksum(output.data() + output.size() - 20U, 20U);
    output[output.size() - 10U] =
        static_cast<std::uint8_t>((checksum >> 8U) & 0xFFU);
    output[output.size() - 9U] =
        static_cast<std::uint8_t>(checksum & 0xFFU);
}

void append_ipv6_header(std::vector<std::uint8_t>& output,
                        const std::array<std::uint8_t, 16>& source,
                        const std::array<std::uint8_t, 16>& destination,
                        std::uint8_t next_header,
                        std::size_t payload_length) {
    append_u8(output, 0x60U);
    append_u8(output, 0U);
    append_u16(output, 0U);
    append_u16(output, static_cast<std::uint16_t>(payload_length));
    append_u8(output, next_header);
    append_u8(output, 64U);
    append_bytes(output, source, 16U);
    append_bytes(output, destination, 16U);
}

std::vector<std::uint8_t> make_udp(std::uint16_t source_port,
                                   std::uint16_t destination_port,
                                   const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> udp;
    append_u16(udp, source_port);
    append_u16(udp, destination_port);
    append_u16(udp, static_cast<std::uint16_t>(8U + payload.size()));
    append_u16(udp, 0U);
    udp.insert(udp.end(), payload.begin(), payload.end());
    return udp;
}

std::vector<std::uint8_t> make_inner_ipv4_ethernet(
    const MacAddress& source_mac, std::uint8_t source_last,
    std::uint8_t destination_last, std::uint8_t protocol,
    const std::vector<std::uint8_t>& l4) {
    std::vector<std::uint8_t> frame;
    append_mac(frame, MacAddress{{0x02U, 0x00U, 0x00U, 0x00U, 0x02U, 0x01U}});
    append_mac(frame, source_mac);
    append_u16(frame, vpcgw::kEtherTypeIpv4);
    append_ipv4_header(frame, ipv4_bytes(10U, 10U, 0U, source_last),
                       ipv4_bytes(10U, 10U, 0U, destination_last), protocol,
                       l4.size());
    frame.insert(frame.end(), l4.begin(), l4.end());
    return frame;
}

std::vector<std::uint8_t> make_inner_ipv6_ethernet(
    const MacAddress& source_mac, std::uint8_t source_last,
    std::uint8_t destination_last, std::uint8_t protocol,
    const std::vector<std::uint8_t>& l4) {
    std::vector<std::uint8_t> frame;
    append_mac(frame, MacAddress{{0x02U, 0x00U, 0x00U, 0x00U, 0x02U, 0x02U}});
    append_mac(frame, source_mac);
    append_u16(frame, vpcgw::kEtherTypeIpv6);
    append_ipv6_header(frame, ipv6_bytes(0x01U, source_last),
                       ipv6_bytes(0x01U, destination_last), protocol,
                       l4.size());
    frame.insert(frame.end(), l4.begin(), l4.end());
    return frame;
}

std::vector<std::uint8_t> make_option(std::uint16_t option_class,
                                      std::uint8_t type, bool critical,
                                      const std::vector<std::uint8_t>& value) {
    std::size_t units = (value.size() + 3U) / 4U;
    if (units > 31U) {
        units = 31U;
    }
    std::vector<std::uint8_t> option;
    append_u16(option, option_class);
    append_u8(option,
              static_cast<std::uint8_t>(type |
                                        (critical ? 0x80U : 0x00U)));
    append_u8(option, static_cast<std::uint8_t>(units));
    for (std::size_t i = 0U; i < units * 4U; ++i) {
        if (i < value.size()) {
            append_u8(option, value[i]);
        } else {
            append_u8(option, 0U);
        }
    }
    return option;
}

std::vector<std::uint8_t> make_geneve(
    std::uint16_t protocol_type, std::uint16_t vni,
    const std::vector<std::uint8_t>& options,
    const std::vector<std::uint8_t>& inner, bool oam = false,
    bool critical = true, std::uint8_t version = 0U) {
    std::vector<std::uint8_t> geneve;
    std::uint8_t first =
        static_cast<std::uint8_t>(version << 6U);
    if (oam) {
        first = static_cast<std::uint8_t>(first | 0x20U);
    }
    if (critical) {
        first = static_cast<std::uint8_t>(first | 0x10U);
    }
    append_u8(geneve, first);
    append_u8(geneve,
              static_cast<std::uint8_t>((options.size() / 4U) & 0x3FU));
    append_u16(geneve, protocol_type);
    append_u8(geneve, static_cast<std::uint8_t>((vni >> 16U) & 0xFFU));
    append_u8(geneve, static_cast<std::uint8_t>((vni >> 8U) & 0xFFU));
    append_u8(geneve, static_cast<std::uint8_t>(vni & 0xFFU));
    append_u8(geneve, 0U);
    geneve.insert(geneve.end(), options.begin(), options.end());
    geneve.insert(geneve.end(), inner.begin(), inner.end());
    return geneve;
}

std::vector<std::uint8_t> make_vxlan(
    std::uint16_t vni, const std::vector<std::uint8_t>& inner,
    std::uint8_t flags = 0x08U, std::uint8_t reserved_one = 0U,
    std::uint8_t reserved_two = 0U) {
    std::vector<std::uint8_t> vxlan;
    append_u8(vxlan, flags);
    append_u8(vxlan, reserved_one);
    append_u8(vxlan, 0U);
    append_u8(vxlan, 0U);
    append_u8(vxlan, static_cast<std::uint8_t>((vni >> 16U) & 0xFFU));
    append_u8(vxlan, static_cast<std::uint8_t>((vni >> 8U) & 0xFFU));
    append_u8(vxlan, static_cast<std::uint8_t>(vni & 0xFFU));
    append_u8(vxlan, reserved_two);
    vxlan.insert(vxlan.end(), inner.begin(), inner.end());
    return vxlan;
}

std::vector<std::uint8_t> make_outer_ipv4(
    const std::vector<std::uint8_t>& tunnel_payload,
    std::uint8_t outer_source_last, std::uint16_t tunnel_port) {
    std::vector<std::uint8_t> udp =
        make_udp(kOuterUdpSourcePort, tunnel_port, tunnel_payload);
    std::vector<std::uint8_t> frame;
    append_mac(frame, MacAddress{{0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U}});
    append_mac(frame, MacAddress{{0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x66U}});
    append_u16(frame, vpcgw::kEtherTypeIpv4);
    append_ipv4_header(frame, ipv4_bytes(10U, 0U, 0U, outer_source_last),
                       ipv4_bytes(10U, 0U, 0U, 1U), 17U, udp.size());
    frame.insert(frame.end(), udp.begin(), udp.end());
    return frame;
}

std::vector<std::uint8_t> make_outer_ipv6(
    const std::vector<std::uint8_t>& tunnel_payload,
    std::size_t extension_headers = 0U) {
    std::vector<std::uint8_t> udp =
        make_udp(kOuterUdpSourcePort, vpcgw::kGeneveUdpPort,
                 tunnel_payload);
    std::vector<std::uint8_t> payload;
    for (std::size_t i = 0U; i < extension_headers; ++i) {
        append_u8(payload, 60U);
        append_u8(payload, 0U);
        for (std::size_t j = 0U; j < 6U; ++j) {
            append_u8(payload, 0U);
        }
    }
    if (extension_headers != 0U) {
        payload[0] = 60U;
        for (std::size_t i = 1U; i < extension_headers; ++i) {
            payload[i * 8U] = 60U;
        }
        payload[(extension_headers - 1U) * 8U] = 17U;
    }
    payload.insert(payload.end(), udp.begin(), udp.end());

    std::vector<std::uint8_t> frame;
    append_mac(frame, MacAddress{{0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U}});
    append_mac(frame, MacAddress{{0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x77U}});
    append_u16(frame, vpcgw::kEtherTypeIpv6);
    append_ipv6_header(
        frame, ipv6_bytes(0x00U, 0x10U), ipv6_bytes(0x00U, 0x01U),
        extension_headers == 0U ? 17U : 60U, payload.size());
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

GatewayConfig make_config() {
    GatewayConfig config;
    config.vtep_bindings.push_back(
        VtepBinding{IpAddress::v4(10U, 0U, 0U, 10U), kTestVni});
    config.vtep_bindings.push_back(
        VtepBinding{IpAddress::v6(ipv6_bytes(0x00U, 0x10U)), kTestVni6});

    TenantPolicy tenant;
    tenant.vni = kTestVni;
    tenant.allowed_source_macs.push_back(mac(0x01U));
    tenant.allowed_source_prefixes.push_back(
        IpPrefix{IpAddress::v4(10U, 10U, 0U, 0U), 16U});

    TenantPolicy tenant6;
    tenant6.vni = kTestVni6;
    tenant6.allowed_source_macs.push_back(mac(0x11U));
    tenant6.allowed_source_prefixes.push_back(
        IpPrefix{IpAddress::v6(ipv6_bytes(0x01U, 0x00U)), 48U});

    config.tenants.push_back(tenant);
    config.tenants.push_back(tenant6);
    return config;
}

std::vector<std::uint8_t> good_options() {
    std::vector<std::uint8_t> options =
        make_option(vpcgw::kGeneveClassSecurity,
                    vpcgw::kGeneveSecurityGroupType, true,
                    std::vector<std::uint8_t>{0x00U, 0x00U, 0x00U, 0x2AU});
    const std::vector<std::uint8_t> mac_tag =
        make_option(vpcgw::kGeneveClassSecurity, vpcgw::kGeneveMacAuthType,
                    true,
                    std::vector<std::uint8_t>{0x02U, 0x00U, 0x00U, 0x00U,
                                              0x01U, 0x01U});
    options.insert(options.end(), mac_tag.begin(), mac_tag.end());
    const std::vector<std::uint8_t> opaque =
        make_option(0x2222U, 0x03U, false,
                    std::vector<std::uint8_t>{0xDEU, 0xADU, 0xBEU, 0xEFU});
    options.insert(options.end(), opaque.begin(), opaque.end());
    return options;
}

std::vector<std::uint8_t> good_inner_ipv4() {
    return make_inner_ipv4_ethernet(mac(0x01U), 5U, 9U, 6U, {});
}

std::vector<std::uint8_t> good_geneve_packet() {
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), good_inner_ipv4());
    return make_outer_ipv4(geneve, 10U, vpcgw::kGeneveUdpPort);
}

void test_compliant_geneve() {
    const GatewayVerifier verifier(make_config());
    const VerificationResult result = verifier.verify(good_geneve_packet());
    expect_error(result, ErrorCode::kOk, "compliant Geneve is accepted");
    check(result.tunnel_type == vpcgw::TunnelType::kGeneve,
          "Geneve tunnel type is reported");
    check(result.vni == kTestVni, "Geneve VNI is reported");
    check(result.geneve_options.size() == 3U,
          "all Geneve options are reported");
    check(result.inner_source == IpAddress::v4(10U, 10U, 0U, 5U),
          "inner IPv4 source is reported");
    check(result.inner_source_mac == mac(0x01U),
          "inner Ethernet source is reported");
}

void test_unknown_critical_option() {
    std::vector<std::uint8_t> options = good_options();
    const std::vector<std::uint8_t> unknown =
        make_option(0x3333U, 0x05U, true,
                    std::vector<std::uint8_t>{1U, 2U, 3U, 4U});
    options.insert(options.end(), unknown.begin(), unknown.end());
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni, options,
                    good_inner_ipv4());
    const GatewayVerifier verifier(make_config());
    expect_error(verifier.verify(make_outer_ipv4(
                     geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kGeneveUnknownCriticalOption,
                 "unknown critical Geneve option is denied");
}

void test_duplicate_security_option() {
    std::vector<std::uint8_t> options =
        make_option(vpcgw::kGeneveClassSecurity,
                    vpcgw::kGeneveSecurityGroupType, true,
                    std::vector<std::uint8_t>{0U, 0U, 0U, 1U});
    const std::vector<std::uint8_t> duplicate =
        make_option(vpcgw::kGeneveClassSecurity,
                    vpcgw::kGeneveSecurityGroupType, true,
                    std::vector<std::uint8_t>{0U, 0U, 0U, 2U});
    options.insert(options.end(), duplicate.begin(), duplicate.end());
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni, options,
                    good_inner_ipv4());
    const GatewayVerifier verifier(make_config());
    expect_error(verifier.verify(make_outer_ipv4(
                     geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kGeneveDuplicateSecurityOption,
                 "duplicate security label option is denied");
}

void test_geneve_header_checks() {
    const GatewayVerifier verifier(make_config());
    const std::vector<std::uint8_t> inner = good_inner_ipv4();
    const std::vector<std::uint8_t> options = good_options();

    std::vector<std::uint8_t> packet =
        make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                    kTestVni, options, inner, false, true, 1U),
                        10U, vpcgw::kGeneveUdpPort);
    expect_error(verifier.verify(packet), ErrorCode::kGeneveVersion,
                 "non-zero Geneve version is denied");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner, true),
                             10U, vpcgw::kGeneveUdpPort);
    expect_error(verifier.verify(packet), ErrorCode::kGeneveOamUnsupported,
                 "unsupported Geneve OAM packet is denied");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner),
                             10U, vpcgw::kGeneveUdpPort);
    packet[42] = static_cast<std::uint8_t>(packet[42] | 0x01U);
    expect_error(verifier.verify(packet), ErrorCode::kGeneveReservedBits,
                 "non-zero Geneve header reserved bit is denied");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner),
                             10U, vpcgw::kGeneveUdpPort);
    packet[43] = 1U;
    expect_error(verifier.verify(packet), ErrorCode::kGeneveOptionTruncated,
                 "Geneve Opt Len mismatch cannot hide payload bytes");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner),
                             10U, vpcgw::kGeneveUdpPort);
    packet[53] = 0x20U;
    expect_error(verifier.verify(packet), ErrorCode::kGeneveOptionReservedBits,
                 "non-zero Geneve option reserved bits are denied");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner),
                             10U, vpcgw::kGeneveUdpPort);
    packet[53] = 0x1FU;
    expect_error(verifier.verify(packet), ErrorCode::kGeneveOptionTruncated,
                 "Geneve option overrun is denied");

    packet = make_outer_ipv4(make_geneve(vpcgw::kEtherTypeTransparentEthernet,
                                         kTestVni, options, inner),
                             10U, vpcgw::kGeneveUdpPort);
    packet[49] = 1U;
    expect_error(verifier.verify(packet), ErrorCode::kGeneveReservedBits,
                 "non-zero Geneve VNI reserved byte is denied");
}

void test_vxlan() {
    const GatewayVerifier verifier(make_config());
    const std::vector<std::uint8_t> vxlan =
        make_vxlan(kTestVni, good_inner_ipv4());
    const std::vector<std::uint8_t> packet =
        make_outer_ipv4(vxlan, 10U, vpcgw::kVxlanUdpPort);

    const VerificationResult result = verifier.verify(packet);
    expect_error(result, ErrorCode::kOk, "compliant VXLAN is accepted");
    check(result.tunnel_type == vpcgw::TunnelType::kVxlan,
          "VXLAN tunnel type is reported");

    std::vector<std::uint8_t> bad_packet = packet;
    bad_packet[42] = 0x09U;
    expect_error(verifier.verify(bad_packet), ErrorCode::kVxlanFlags,
                 "VXLAN non-I flag bit is denied");

    bad_packet = packet;
    bad_packet[43] = 1U;
    expect_error(verifier.verify(bad_packet), ErrorCode::kVxlanReservedBits,
                 "VXLAN 24-bit reserved field is checked");

    bad_packet = packet;
    bad_packet[49] = 1U;
    expect_error(verifier.verify(bad_packet), ErrorCode::kVxlanReservedBits,
                 "VXLAN 8-bit reserved field is checked");
}

void test_cross_tenant_and_spoofing() {
    const GatewayVerifier verifier(make_config());

    GatewayConfig mismatch_config = make_config();
    mismatch_config.vtep_bindings.clear();
    mismatch_config.vtep_bindings.push_back(
        VtepBinding{IpAddress::v4(10U, 0U, 0U, 10U), 200U});
    const GatewayVerifier mismatch_verifier(mismatch_config);
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), good_inner_ipv4());
    expect_error(mismatch_verifier.verify(make_outer_ipv4(
                     geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kVtepVniMismatch,
                 "outer VTEP and VNI ownership mismatch is denied");

    std::vector<std::uint8_t> spoofed = make_inner_ipv4_ethernet(
        mac(0x01U), 5U, 9U, 6U, {});
    spoofed[26] = 10U;
    spoofed[27] = 20U;
    spoofed[28] = 0U;
    spoofed[29] = 5U;
    fix_ipv4_checksum(spoofed, 14U);
    const std::vector<std::uint8_t> spoofed_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), spoofed);
    expect_error(verifier.verify(make_outer_ipv4(
                     spoofed_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kInnerSourceIpDenied,
                 "inner source IPv4 outside tenant CIDR is denied");

    const std::vector<std::uint8_t> bad_mac_inner =
        make_inner_ipv4_ethernet(mac(0x02U), 5U, 9U, 6U, {});
    const std::vector<std::uint8_t> bad_mac_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), bad_mac_inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     bad_mac_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kInnerSourceMacDenied,
                 "inner source MAC outside tenant allowlist is denied");

    const std::vector<std::uint8_t> link_local_inner =
        make_inner_ipv4_ethernet(mac(0x01U), 5U, 9U, 6U, {});
    std::vector<std::uint8_t> link_local = link_local_inner;
    link_local[26] = 169U;
    link_local[27] = 254U;
    link_local[28] = 1U;
    link_local[29] = 2U;
    fix_ipv4_checksum(link_local, 14U);
    const std::vector<std::uint8_t> link_local_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), link_local);
    expect_error(verifier.verify(make_outer_ipv4(
                     link_local_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kBlockedInnerAddress,
                 "inner link-local management address is denied");
}

void test_nested_tunnels() {
    const GatewayVerifier verifier(make_config());

    const std::vector<std::uint8_t> nested_udp =
        make_udp(50000U, vpcgw::kVxlanUdpPort,
                 std::vector<std::uint8_t>(8U, 0U));
    std::vector<std::uint8_t> nested_inner =
        make_inner_ipv4_ethernet(mac(0x01U), 5U, 9U, 17U, nested_udp);
    const std::vector<std::uint8_t> nested_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), nested_inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     nested_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kNestedTunnel,
                 "nested VXLAN UDP destination port is denied");

    nested_inner =
        make_inner_ipv4_ethernet(mac(0x01U), 5U, 9U, 47U, {0U, 0U, 0U, 0U});
    const std::vector<std::uint8_t> gre_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), nested_inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     gre_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kNestedTunnel,
                 "inner GRE protocol is denied");

    const std::vector<std::uint8_t> nested_geneve_udp =
        make_udp(50000U, vpcgw::kGeneveUdpPort,
                 std::vector<std::uint8_t>(8U, 0U));
    nested_inner = make_inner_ipv4_ethernet(
        mac(0x01U), 5U, 9U, 17U, nested_geneve_udp);
    const std::vector<std::uint8_t> nested_geneve_packet =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), nested_inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     nested_geneve_packet, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kNestedTunnel,
                 "nested Geneve UDP destination port is denied");

    const std::vector<std::uint8_t> disguised_vxlan =
        make_vxlan(kTestVni, good_inner_ipv4());
    nested_inner = make_inner_ipv4_ethernet(
        mac(0x01U), 5U, 9U, 17U,
        make_udp(50000U, 50000U, disguised_vxlan));
    const std::vector<std::uint8_t> disguised_geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni,
                    good_options(), nested_inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     disguised_geneve, 10U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kNestedTunnel,
                 "nested VXLAN header on an arbitrary UDP port is denied");
}

void test_geneve_native_ip_is_closed_by_default() {
    const std::vector<std::uint8_t> ethernet_inner = good_inner_ipv4();
    const std::vector<std::uint8_t> native_inner(ethernet_inner.begin() + 14,
                                                 ethernet_inner.end());
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeIpv4, kTestVni, good_options(),
                    native_inner);
    const std::vector<std::uint8_t> packet =
        make_outer_ipv4(geneve, 10U, vpcgw::kGeneveUdpPort);

    const GatewayVerifier closed(make_config());
    expect_error(closed.verify(packet), ErrorCode::kGeneveProtocolType,
                 "native-IP Geneve is denied without a source MAC");

    GatewayConfig open_config = make_config();
    open_config.allow_geneve_native_ip = true;
    const GatewayVerifier open(open_config);
    expect_error(open.verify(packet), ErrorCode::kOk,
                 "native-IP Geneve is accepted only when explicitly enabled");
}

void test_outer_validation() {
    const GatewayVerifier verifier(make_config());
    std::vector<std::uint8_t> packet = good_geneve_packet();
    packet[24] = static_cast<std::uint8_t>(packet[24] ^ 0x01U);
    expect_error(verifier.verify(packet), ErrorCode::kIpv4Checksum,
                 "bad outer IPv4 checksum is denied");

    packet = good_geneve_packet();
    packet[20] = 0x20U;
    expect_error(verifier.verify(packet), ErrorCode::kIpv4Fragmented,
                 "outer IPv4 more-fragments packet is denied");

    packet = good_geneve_packet();
    packet[21] = 0x01U;
    expect_error(verifier.verify(packet), ErrorCode::kIpv4Fragmented,
                 "outer IPv4 non-first fragment is denied");

    packet = good_geneve_packet();
    packet[38] = 8U;
    expect_error(verifier.verify(packet), ErrorCode::kUdpLength,
                 "outer UDP length mismatch is denied");

    packet = good_geneve_packet();
    packet[36] = 0x13U;
    packet[37] = 0x89U;
    expect_error(verifier.verify(packet), ErrorCode::kUdpPortNotAllowed,
                 "outer UDP port outside whitelist is denied");

    packet = good_geneve_packet();
    packet[14] = 0x44U;
    expect_error(verifier.verify(packet), ErrorCode::kIpv4HeaderLength,
                 "IPv4 IHL below five is denied");
}

void test_ipv6_outer_and_extension_chain() {
    const GatewayVerifier verifier(make_config());
    const std::vector<std::uint8_t> inner = make_inner_ipv6_ethernet(
        mac(0x11U), 5U, 9U, 6U, {});
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni6,
                    good_options(), inner);

    VerificationResult result = verifier.verify(make_outer_ipv6(geneve));
    expect_error(result, ErrorCode::kOk,
                 "compliant IPv6 outer tunnel is accepted");
    check(result.outer_source.family == IpAddress::Family::kIpv6,
          "IPv6 outer source family is reported");

    result = verifier.verify(make_outer_ipv6(geneve, 2U));
    expect_error(result, ErrorCode::kOk,
                 "bounded IPv6 extension chain is accepted");

    result = verifier.verify(make_outer_ipv6(geneve, 9U));
    expect_error(result, ErrorCode::kIpv6ExtensionDepth,
                 "IPv6 extension chain over depth limit is denied");

    std::vector<std::uint8_t> reordered = make_outer_ipv6(geneve, 2U);
    reordered[54] = 0U;
    expect_error(verifier.verify(reordered), ErrorCode::kIpv6Extension,
                 "IPv6 Hop-by-Hop header outside the first position is denied");
}

void test_ipv6_inner_link_local() {
    GatewayConfig config = make_config();
    config.vtep_bindings.push_back(
        VtepBinding{IpAddress::v4(10U, 0U, 0U, 30U), kTestVni6});
    const GatewayVerifier verifier(config);

    std::vector<std::uint8_t> inner = make_inner_ipv6_ethernet(
        mac(0x11U), 0x05U, 0x09U, 6U, {});
    inner[14U + 8U] = 0xFEU;
    inner[14U + 9U] = 0x80U;
    inner[14U + 24U] = 0x00U;
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni6,
                    good_options(), inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     geneve, 30U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kBlockedInnerAddress,
                 "inner IPv6 link-local source is denied");
}

void test_ipv6_inner_source_spoof() {
    GatewayConfig config = make_config();
    config.vtep_bindings.push_back(
        VtepBinding{IpAddress::v4(10U, 0U, 0U, 30U), kTestVni6});
    const GatewayVerifier verifier(config);

    std::vector<std::uint8_t> inner = make_inner_ipv6_ethernet(
        mac(0x11U), 0x05U, 0x09U, 6U, {});
    inner[14U + 13U] = 0x02U;
    const std::vector<std::uint8_t> geneve =
        make_geneve(vpcgw::kEtherTypeTransparentEthernet, kTestVni6,
                    good_options(), inner);
    expect_error(verifier.verify(make_outer_ipv4(
                     geneve, 30U, vpcgw::kGeneveUdpPort)),
                 ErrorCode::kInnerSourceIpDenied,
                 "inner IPv6 source outside tenant CIDR is denied");
}

void test_configuration_rejects_ambiguous_ports() {
    GatewayConfig config = make_config();
    config.vxlan_udp_ports.push_back(vpcgw::kGeneveUdpPort);
    const GatewayVerifier verifier(config);
    expect_error(verifier.verify(good_geneve_packet()),
                 ErrorCode::kInvalidConfiguration,
                 "ambiguous Geneve/VXLAN port configuration is rejected");
}

void test_truncation_matrix() {
    const GatewayVerifier verifier(make_config());
    const std::vector<std::uint8_t> packet = good_geneve_packet();
    for (std::size_t length = 0U; length < packet.size(); ++length) {
        const VerificationResult result =
            verifier.verify(packet.data(), length);
        check(!result.accepted(),
              "every truncated prefix of a valid packet is rejected");
    }

    check(!verifier.verify(nullptr, 0U).accepted(),
          "null packet is rejected");
    check(!verifier.verify(nullptr, 64U).accepted(),
          "null packet with non-zero length is rejected");
}

}  // namespace

int main() {
    test_compliant_geneve();
    test_unknown_critical_option();
    test_duplicate_security_option();
    test_geneve_header_checks();
    test_vxlan();
    test_cross_tenant_and_spoofing();
    test_nested_tunnels();
    test_geneve_native_ip_is_closed_by_default();
    test_outer_validation();
    test_ipv6_outer_and_extension_chain();
    test_ipv6_inner_link_local();
    test_ipv6_inner_source_spoof();
    test_configuration_rejects_ambiguous_ports();
    test_truncation_matrix();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
