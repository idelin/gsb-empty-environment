#include "frame_builder.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace vswitch::guard;
using namespace framefactory;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void report_failure(const char* file, int line, const std::string& message) {
    ++g_failure_count;
    std::cerr << "  [FAIL] " << file << ":" << line << " " << message << '\n';
}

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_check_count;                                                                         \
        if (!(condition)) {                                                                     \
            report_failure(__FILE__, __LINE__, std::string("CHECK failed: ") + #condition);      \
        }                                                                                        \
    } while (0)

template <typename Actual, typename Expected>
void check_equal_impl(const char* file, int line, const char* actual_expression,
                      const char* expected_expression, const Actual& actual,
                      const Expected& expected) {
    ++g_check_count;
    if (static_cast<long long>(actual) != static_cast<long long>(expected)) {
        report_failure(file, line,
                       std::string("CHECK_EQ failed: ") + actual_expression + " (" +
                           std::to_string(static_cast<long long>(actual)) + ") != " +
                           expected_expression + " (" +
                           std::to_string(static_cast<long long>(expected)) + ")");
    }
}

#define CHECK_EQ(actual, expected)                                                                \
    check_equal_impl(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

std::vector<VlanSpec> vlan100() {
    std::vector<VlanSpec> tags;
    tags.push_back(VlanSpec{kEtherTypeVlan, 100});
    return tags;
}

std::array<uint8_t, 6> router_mac() {
    return mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x01);
}

std::array<uint8_t, 6> client_mac() {
    return mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x02);
}

std::array<uint8_t, 6> dhcp_server_mac() {
    return mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x03);
}

PioSpec whitelisted_pio() {
    PioSpec pio;
    pio.prefix_length = 64;
    pio.flags = 0xC0;
    pio.prefix = parse_ipv6("2001:db8:100::");
    return pio;
}

void test_wire_constants() {
    CHECK_EQ(kEtherTypeIpv6, 0x86DD);
    CHECK_EQ(kEtherTypeVlan, 0x8100);
    CHECK_EQ(kEtherTypeQinQ, 0x88A8);
    CHECK_EQ(kProtoHopByHop, 0);
    CHECK_EQ(kProtoRouting, 43);
    CHECK_EQ(kProtoFragment, 44);
    CHECK_EQ(kProtoAh, 51);
    CHECK_EQ(kProtoDestOptions, 60);
    CHECK_EQ(kProtoIcmpv6, 58);
    CHECK_EQ(kIcmp6RouterAdvertisement, 134);
    CHECK_EQ(kIcmp6Redirect, 137);
    CHECK_EQ(kIcmp6OptionPrefixInformation, 3);
    CHECK_EQ(kIcmp6OptionRdnss, 25);
    CHECK_EQ(kDhcp6ClientPort, 546);
    CHECK_EQ(kDhcp6ServerPort, 547);
    CHECK_EQ(kDhcp6MessageAdvertise, 2);
    CHECK_EQ(kDhcp6MessageReply, 7);
    CHECK_EQ(kDhcp6MessageReconfigure, 10);
    CHECK_EQ(kDhcp6OptionServerId, 2);
}

void test_compliant_ra_authorized() {
    GuardPolicy policy = test_policy();
    PortContext port = router_port(1);
    std::array<uint8_t, 16> source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> destination = parse_ipv6("ff02::1");

    RdnssSpec authorized_dns;
    authorized_dns.servers.push_back(parse_ipv6("2001:db8:100::53"));

    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> rdnss{authorized_dns};

    std::vector<uint8_t> frame = build_ra_frame(router_mac(), source, destination, vlan100(),
                                                 255, prefixes, rdnss);
    Decision decision = inspect_frame(frame, port, policy);

    CHECK(decision.allowed());
    CHECK_EQ(static_cast<int>(decision.reason), static_cast<int>(Reason::Permitted));
    CHECK(decision.frame.well_formed);
    CHECK(decision.frame.ethernet_present);
    CHECK_EQ(decision.frame.ethertype, kEtherTypeIpv6);
    CHECK_EQ(decision.frame.effective_vlan, 100);
    CHECK_EQ(decision.frame.vlan_tags.size(), 1u);
    CHECK_EQ(decision.frame.vlan_tags[0].vid, 100);
    CHECK_EQ(decision.frame.hop_limit, 255);
    CHECK(decision.frame.is_icmpv6);
    CHECK_EQ(decision.frame.icmp_type, kIcmp6RouterAdvertisement);
    CHECK(decision.frame.ra.has_value());
    CHECK(decision.frame.ra->checksum_valid);
    CHECK_EQ(decision.frame.ra->cur_hop_limit, 64);
    CHECK_EQ(decision.frame.ra->router_lifetime, 1800);
    CHECK_EQ(decision.frame.ra->prefixes.size(), 1u);
    CHECK_EQ(decision.frame.ra->prefixes[0].prefix_length, 64);
    CHECK(decision.frame.ra->prefixes[0].prefix == parse_ipv6("2001:db8:100::"));
    CHECK_EQ(decision.frame.ra->rdnss.size(), 1u);
    CHECK_EQ(decision.frame.ra->rdnss[0].servers.size(), 1u);
    CHECK(decision.frame.ra->rdnss[0].servers[0] == parse_ipv6("2001:db8:100::53"));
    CHECK(is_link_local_ipv6(decision.frame.ip_src));
}

void test_compliant_ra_double_vlan() {
    GuardPolicy policy = test_policy();
    std::vector<VlanSpec> tags;
    tags.push_back(VlanSpec{kEtherTypeQinQ, 10, 0, false});
    tags.push_back(VlanSpec{kEtherTypeVlan, 100, 1, true});

    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::vector<uint8_t> frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), tags, 255,
                       prefixes, no_rdnss);

    Decision decision = inspect_frame(frame, router_port(), policy);
    CHECK(decision.allowed());
    CHECK_EQ(static_cast<int>(decision.reason), static_cast<int>(Reason::Permitted));
    CHECK_EQ(decision.frame.vlan_tags.size(), 2u);
    CHECK_EQ(decision.frame.vlan_tags[0].tpid, kEtherTypeQinQ);
    CHECK_EQ(decision.frame.vlan_tags[0].vid, 10);
    CHECK_EQ(decision.frame.vlan_tags[1].tpid, kEtherTypeVlan);
    CHECK_EQ(decision.frame.vlan_tags[1].vid, 100);
    CHECK_EQ(decision.frame.effective_vlan, 100);
}

void test_compliant_dhcpv6_advertise() {
    GuardPolicy policy = test_policy();
    std::vector<uint8_t> duid = authorized_duid();
    std::vector<DhcpOptionSpec> options{server_id_option(duid)};
    std::vector<uint8_t> dhcp = build_dhcpv6(kDhcp6MessageAdvertise, 0x123456u, options);
    std::vector<uint8_t> udp = build_udp(kDhcp6ServerPort, kDhcp6ClientPort, dhcp);
    std::array<uint8_t, 16> server_source = parse_ipv6("fe80::3");
    std::array<uint8_t, 16> client_destination = parse_ipv6("fe80::2");
    std::vector<uint8_t> ipv6 = build_ipv6(server_source, client_destination, 64, kProtoUdp, udp);
    std::vector<uint8_t> frame =
        build_ethernet(client_mac(), dhcp_server_mac(), vlan100(), kEtherTypeIpv6, ipv6);

    Decision decision = inspect_frame(frame, dhcp_server_port(2), policy);
    CHECK(decision.allowed());
    CHECK_EQ(static_cast<int>(decision.reason), static_cast<int>(Reason::Permitted));
    CHECK(decision.frame.is_udp);
    CHECK_EQ(decision.frame.udp_source_port, kDhcp6ServerPort);
    CHECK_EQ(decision.frame.udp_destination_port, kDhcp6ClientPort);
    CHECK(decision.frame.dhcpv6.has_value());
    CHECK_EQ(decision.frame.dhcpv6->message_type, kDhcp6MessageAdvertise);
    const DhcpOptionInfo* server_id = decision.frame.dhcpv6->find_option(kDhcp6OptionServerId);
    CHECK(server_id != nullptr);
    if (server_id != nullptr) {
        CHECK(server_id->data == duid);
    }
}

void test_fragment_hidden_ra_blocked() {
    GuardPolicy policy = test_policy();
    std::array<uint8_t, 16> source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> destination = parse_ipv6("ff02::1");
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::vector<uint8_t> ra =
        build_ra(source, destination, 64, 0, 1800, prefixes, no_rdnss);

    std::vector<uint8_t> atomic_fragment =
        build_fragment_header(kProtoIcmpv6, 0, false, 0xDEADBEEFu);
    std::vector<uint8_t> atomic_payload;
    atomic_payload.insert(atomic_payload.end(), atomic_fragment.begin(), atomic_fragment.end());
    atomic_payload.insert(atomic_payload.end(), ra.begin(), ra.end());
    std::vector<uint8_t> atomic_ipv6 =
        build_ipv6(source, destination, 255, kProtoFragment, atomic_payload);
    std::vector<uint8_t> atomic_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), vlan100(),
                        kEtherTypeIpv6, atomic_ipv6);

    Decision host_decision = inspect_frame(atomic_frame, host_port(10), policy);
    CHECK(!host_decision.allowed());
    CHECK_EQ(static_cast<int>(host_decision.reason),
             static_cast<int>(Reason::FragmentHeaderPresent));
    CHECK(host_decision.frame.has_fragment_header);
    CHECK(host_decision.frame.fragment_is_atomic);
    CHECK_EQ(host_decision.frame.fragment_offset, 0);
    CHECK(!host_decision.frame.fragment_more);
    CHECK_EQ(host_decision.frame.extension_headers.size(), 1u);

    Decision router_decision = inspect_frame(atomic_frame, router_port(1), policy);
    CHECK(!router_decision.allowed());
    CHECK_EQ(static_cast<int>(router_decision.reason),
             static_cast<int>(Reason::FragmentHeaderPresent));

    std::vector<uint8_t> second_fragment =
        build_fragment_header(kProtoIcmpv6, 1, false, 0xDEADBEEFu);
    std::vector<uint8_t> hidden_ra_tail(48, 0xAA);
    std::vector<uint8_t> second_payload;
    second_payload.insert(second_payload.end(), second_fragment.begin(), second_fragment.end());
    second_payload.insert(second_payload.end(), hidden_ra_tail.begin(), hidden_ra_tail.end());
    std::vector<uint8_t> second_ipv6 =
        build_ipv6(source, destination, 255, kProtoFragment, second_payload);
    std::vector<uint8_t> second_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), {},
                        kEtherTypeIpv6, second_ipv6);

    Decision second_decision = inspect_frame(second_frame, host_port(10), policy);
    CHECK(!second_decision.allowed());
    CHECK_EQ(static_cast<int>(second_decision.reason),
             static_cast<int>(Reason::FragmentHeaderPresent));
    CHECK_EQ(second_decision.frame.fragment_offset, 1);
    CHECK(second_decision.frame.well_formed);
}

void test_untrusted_port_ra_redirect_blocked() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::vector<uint8_t> valid_ra =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, no_rdnss);

    Decision ra_on_host = inspect_frame(valid_ra, host_port(10), policy);
    CHECK(!ra_on_host.allowed());
    CHECK_EQ(static_cast<int>(ra_on_host.reason),
             static_cast<int>(Reason::RaFromUntrustedPort));

    Decision ra_on_dhcp_only_port = inspect_frame(valid_ra, dhcp_server_port(2), policy);
    CHECK(!ra_on_dhcp_only_port.allowed());
    CHECK_EQ(static_cast<int>(ra_on_dhcp_only_port.reason),
             static_cast<int>(Reason::RaFromUntrustedPort));

    std::array<uint8_t, 16> redirect_source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> redirect_destination = parse_ipv6("fe80::100");
    std::array<uint8_t, 16> redirect_target = parse_ipv6("fe80::aa");
    std::array<uint8_t, 16> redirected_destination = parse_ipv6("2001:db8:100::1");
    std::vector<uint8_t> redirect_message = build_redirect(
        redirect_source, redirect_destination, redirect_target, redirected_destination);
    std::vector<uint8_t> redirect_ipv6 =
        build_ipv6(redirect_source, redirect_destination, 255, kProtoIcmpv6, redirect_message);
    std::vector<uint8_t> redirect_frame =
        build_ethernet(client_mac(), router_mac(), vlan100(), kEtherTypeIpv6, redirect_ipv6);

    Decision redirect_on_host = inspect_frame(redirect_frame, host_port(10), policy);
    CHECK(!redirect_on_host.allowed());
    CHECK_EQ(static_cast<int>(redirect_on_host.reason),
             static_cast<int>(Reason::RedirectFromUntrustedPort));

    Decision redirect_on_router = inspect_frame(redirect_frame, router_port(1), policy);
    CHECK(redirect_on_router.allowed());
    CHECK_EQ(static_cast<int>(redirect_on_router.reason),
             static_cast<int>(Reason::Permitted));
    CHECK(redirect_on_router.frame.redirect.has_value());
    CHECK(redirect_on_router.frame.redirect->checksum_valid);
}

void test_ra_hoplimit_and_source_validation() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;

    std::vector<uint8_t> low_hoplimit_ra =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                        64, prefixes, no_rdnss);
    Decision low_hop = inspect_frame(low_hoplimit_ra, router_port(), policy);
    CHECK(!low_hop.allowed());
    CHECK_EQ(static_cast<int>(low_hop.reason),
             static_cast<int>(Reason::IcmpHopLimitInvalid));

    std::vector<uint8_t> global_source_ra =
        build_ra_frame(router_mac(), parse_ipv6("2001:db8:100::1"), parse_ipv6("ff02::1"),
                       vlan100(), 255, prefixes, no_rdnss);
    Decision global_source = inspect_frame(global_source_ra, router_port(), policy);
    CHECK(!global_source.allowed());
    CHECK_EQ(static_cast<int>(global_source.reason),
             static_cast<int>(Reason::IcmpSourceNotLinkLocal));

    std::vector<uint8_t> site_local_source_ra =
        build_ra_frame(router_mac(), parse_ipv6("fec0::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, no_rdnss);
    Decision site_local = inspect_frame(site_local_source_ra, router_port(), policy);
    CHECK(!site_local.allowed());
    CHECK_EQ(static_cast<int>(site_local.reason),
             static_cast<int>(Reason::IcmpSourceNotLinkLocal));
}

void test_bad_checksums_blocked() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::vector<uint8_t> bad_ra =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, no_rdnss, true);

    Decision ra_decision = inspect_frame(bad_ra, router_port(), policy);
    CHECK(!ra_decision.allowed());
    CHECK_EQ(static_cast<int>(ra_decision.reason),
             static_cast<int>(Reason::IcmpChecksumInvalid));
    CHECK(ra_decision.frame.ra.has_value());
    CHECK(!ra_decision.frame.ra->checksum_valid);

    std::vector<uint8_t> bad_redirect = build_redirect(
        parse_ipv6("fe80::1"), parse_ipv6("fe80::100"), parse_ipv6("fe80::aa"),
        parse_ipv6("2001:db8:100::1"), true);
    std::vector<uint8_t> ipv6 = build_ipv6(parse_ipv6("fe80::1"), parse_ipv6("fe80::100"), 255,
                                            kProtoIcmpv6, bad_redirect);
    std::vector<uint8_t> frame =
        build_ethernet(client_mac(), router_mac(), vlan100(), kEtherTypeIpv6, ipv6);
    Decision redirect_decision = inspect_frame(frame, router_port(), policy);
    CHECK(!redirect_decision.allowed());
    CHECK_EQ(static_cast<int>(redirect_decision.reason),
             static_cast<int>(Reason::IcmpChecksumInvalid));
}

void test_prefix_whitelist_enforcement() {
    GuardPolicy policy = test_policy();
    std::vector<RdnssSpec> no_rdnss;

    PioSpec outside_prefix;
    outside_prefix.prefix_length = 64;
    outside_prefix.prefix = parse_ipv6("2001:db8:999::");
    std::vector<PioSpec> outside{outside_prefix};
    std::vector<uint8_t> evil_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, outside, no_rdnss);
    Decision evil = inspect_frame(evil_frame, router_port(), policy);
    CHECK(!evil.allowed());
    CHECK_EQ(static_cast<int>(evil.reason), static_cast<int>(Reason::RaPrefixNotWhitelisted));

    PioSpec neighbor_subnet;
    neighbor_subnet.prefix_length = 64;
    neighbor_subnet.prefix = parse_ipv6("2001:db8:101::");
    std::vector<PioSpec> neighbor{neighbor_subnet};
    std::vector<uint8_t> neighbor_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, neighbor, no_rdnss);
    Decision neighbor_decision = inspect_frame(neighbor_frame, router_port(), policy);
    CHECK(!neighbor_decision.allowed());
    CHECK_EQ(static_cast<int>(neighbor_decision.reason),
             static_cast<int>(Reason::RaPrefixNotWhitelisted));

    PioSpec too_broad;
    too_broad.prefix_length = 32;
    too_broad.prefix = parse_ipv6("2001:db8::");
    std::vector<PioSpec> broad{too_broad};
    std::vector<uint8_t> broad_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, broad, no_rdnss);
    Decision broad_decision = inspect_frame(broad_frame, router_port(), policy);
    CHECK(!broad_decision.allowed());
    CHECK_EQ(static_cast<int>(broad_decision.reason),
             static_cast<int>(Reason::RaPrefixNotWhitelisted));

    GuardPolicy contained_policy;
    VlanPolicy vlan_policy;
    vlan_policy.vlan_id = 100;
    vlan_policy.ra_prefix_whitelist.push_back(Prefix6{parse_ipv6("2001:db8:100::"), 48});
    contained_policy.vlans.push_back(vlan_policy);

    PioSpec more_specific;
    more_specific.prefix_length = 64;
    more_specific.prefix = parse_ipv6("2001:db8:100:1::");
    std::vector<PioSpec> specific{more_specific};
    std::vector<uint8_t> specific_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, specific, no_rdnss);
    Decision specific_decision = inspect_frame(specific_frame, router_port(), contained_policy);
    CHECK(specific_decision.allowed());
    CHECK_EQ(static_cast<int>(specific_decision.reason),
             static_cast<int>(Reason::Permitted));

    PioSpec good = whitelisted_pio();
    PioSpec bad = outside_prefix;
    std::vector<PioSpec> mixed{good, bad};
    std::vector<uint8_t> mixed_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, mixed, no_rdnss);
    Decision mixed_decision = inspect_frame(mixed_frame, router_port(), policy);
    CHECK(!mixed_decision.allowed());
    CHECK_EQ(static_cast<int>(mixed_decision.reason),
             static_cast<int>(Reason::RaPrefixNotWhitelisted));
}

void test_rdnss_enforcement() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};

    RdnssSpec forged;
    forged.servers.push_back(parse_ipv6("2001:db8:dead::53"));
    std::vector<RdnssSpec> forged_options{forged};
    std::vector<uint8_t> forged_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, forged_options);
    Decision forged_decision = inspect_frame(forged_frame, router_port(), policy);
    CHECK(!forged_decision.allowed());
    CHECK_EQ(static_cast<int>(forged_decision.reason),
             static_cast<int>(Reason::RaRdnssNotAuthorized));

    RdnssSpec mixed_dns;
    mixed_dns.servers.push_back(parse_ipv6("2001:db8:100::53"));
    mixed_dns.servers.push_back(parse_ipv6("2001:db8:evil::53"));
    std::vector<RdnssSpec> mixed_options{mixed_dns};
    std::vector<uint8_t> mixed_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, mixed_options);
    Decision mixed_decision = inspect_frame(mixed_frame, router_port(), policy);
    CHECK(!mixed_decision.allowed());
    CHECK_EQ(static_cast<int>(mixed_decision.reason),
             static_cast<int>(Reason::RaRdnssNotAuthorized));

    GuardPolicy no_dns_policy;
    VlanPolicy vlan_policy;
    vlan_policy.vlan_id = 100;
    vlan_policy.ra_prefix_whitelist.push_back(Prefix6{parse_ipv6("2001:db8:100::"), 64});
    no_dns_policy.vlans.push_back(vlan_policy);

    std::vector<uint8_t> rdnss_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), vlan100(),
                       255, prefixes, forged_options);
    Decision no_dns_decision = inspect_frame(rdnss_frame, router_port(), no_dns_policy);
    CHECK(!no_dns_decision.allowed());
    CHECK_EQ(static_cast<int>(no_dns_decision.reason),
             static_cast<int>(Reason::RaRdnssNotAuthorized));
}

void test_extension_chain_depth() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::array<uint8_t, 16> source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> destination = parse_ipv6("ff02::1");
    std::vector<uint8_t> ra = build_ra(source, destination, 64, 0, 1800, prefixes, no_rdnss);

    std::vector<uint8_t> deep_types;
    for (unsigned index = 0; index < 12; ++index) {
        deep_types.push_back(kProtoDestOptions);
    }
    std::vector<uint8_t> deep_payload = chain_extensions(deep_types, kProtoIcmpv6, ra);
    std::vector<uint8_t> deep_ipv6 =
        build_ipv6(source, destination, 255, kProtoDestOptions, deep_payload);
    std::vector<uint8_t> deep_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), vlan100(),
                        kEtherTypeIpv6, deep_ipv6);

    Decision deep = inspect_frame(deep_frame, router_port(), policy);
    CHECK(!deep.allowed());
    CHECK_EQ(static_cast<int>(deep.reason),
             static_cast<int>(Reason::ExtensionChainTooDeep));
    CHECK_EQ(deep.frame.extension_headers.size(), 12u);

    std::vector<uint8_t> short_types{kProtoHopByHop, kProtoDestOptions};
    std::vector<uint8_t> short_payload = chain_extensions(short_types, kProtoIcmpv6, ra);
    std::vector<uint8_t> short_ipv6 =
        build_ipv6(source, destination, 255, kProtoHopByHop, short_payload);
    std::vector<uint8_t> short_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), vlan100(),
                        kEtherTypeIpv6, short_ipv6);

    Decision short_decision = inspect_frame(short_frame, router_port(), policy);
    CHECK(short_decision.allowed());
    CHECK_EQ(static_cast<int>(short_decision.reason), static_cast<int>(Reason::Permitted));
    CHECK_EQ(short_decision.frame.extension_headers.size(), 2u);
    CHECK_EQ(short_decision.frame.extension_headers[0].type, kProtoHopByHop);
    CHECK_EQ(short_decision.frame.extension_headers[1].type, kProtoDestOptions);
    CHECK(short_decision.frame.ra.has_value());
    CHECK(short_decision.frame.ra->checksum_valid);

    GuardPolicy tight_policy = test_policy();
    tight_policy.max_extension_headers = 1;
    Decision tight = inspect_frame(short_frame, router_port(), tight_policy);
    CHECK(!tight.allowed());
    CHECK_EQ(static_cast<int>(tight.reason),
             static_cast<int>(Reason::ExtensionChainTooDeep));
}

void test_all_extension_header_types_parsed() {
    GuardPolicy policy = test_policy();
    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::array<uint8_t, 16> source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> destination = parse_ipv6("ff02::1");
    std::vector<uint8_t> ra = build_ra(source, destination, 64, 0, 1800, prefixes, no_rdnss);

    std::vector<uint8_t> types{kProtoHopByHop, kProtoRouting, kProtoDestOptions, kProtoAh};
    std::vector<uint8_t> chain = chain_extensions(types, kProtoIcmpv6, ra);
    std::vector<uint8_t> ipv6 =
        build_ipv6(source, destination, 255, kProtoHopByHop, chain);
    std::vector<uint8_t> frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), vlan100(),
                        kEtherTypeIpv6, ipv6);

    Decision decision = inspect_frame(frame, router_port(), policy);
    CHECK(decision.allowed());
    CHECK_EQ(decision.frame.extension_headers.size(), 4u);
    CHECK_EQ(decision.frame.extension_headers[0].type, kProtoHopByHop);
    CHECK_EQ(decision.frame.extension_headers[1].type, kProtoRouting);
    CHECK_EQ(decision.frame.extension_headers[2].type, kProtoDestOptions);
    CHECK_EQ(decision.frame.extension_headers[3].type, kProtoAh);
    for (const ExtensionHeaderInfo& header : decision.frame.extension_headers) {
        CHECK_EQ(header.length, 8u);
    }
    CHECK(decision.frame.ra.has_value());
    CHECK(decision.frame.ra->checksum_valid);

    std::vector<uint8_t> ah_header(12, 0);
    ah_header[0] = kProtoIcmpv6;
    ah_header[1] = 1;
    std::vector<uint8_t> ah_payload = ah_header;
    ah_payload.insert(ah_payload.end(), ra.begin(), ra.end());
    std::vector<uint8_t> ah_ipv6 =
        build_ipv6(source, destination, 255, kProtoAh, ah_payload);
    std::vector<uint8_t> ah_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), vlan100(),
                        kEtherTypeIpv6, ah_ipv6);
    Decision ah_decision = inspect_frame(ah_frame, router_port(), policy);
    CHECK(ah_decision.allowed());
    CHECK_EQ(ah_decision.frame.extension_headers.size(), 1u);
    CHECK_EQ(ah_decision.frame.extension_headers[0].type, kProtoAh);
    CHECK_EQ(ah_decision.frame.extension_headers[0].length, 12u);
    CHECK(ah_decision.frame.ra.has_value());
    CHECK(ah_decision.frame.ra->checksum_valid);
}

void test_dhcpv6_shield() {
    GuardPolicy policy = test_policy();
    std::vector<uint8_t> correct_duid = authorized_duid();
    std::array<uint8_t, 16> server_source = parse_ipv6("fe80::3");
    std::array<uint8_t, 16> client_destination = parse_ipv6("fe80::2");

    for (uint8_t message_type : {kDhcp6MessageAdvertise, kDhcp6MessageReply,
                                  kDhcp6MessageReconfigure}) {
        std::vector<DhcpOptionSpec> options{server_id_option(correct_duid)};
        std::vector<uint8_t> dhcp = build_dhcpv6(message_type, 0x010203u, options);
        std::vector<uint8_t> udp = build_udp(kDhcp6ServerPort, kDhcp6ClientPort, dhcp);
        std::vector<uint8_t> ipv6 = build_ipv6(server_source, client_destination, 64,
                                                 kProtoUdp, udp);
        std::vector<uint8_t> frame =
            build_ethernet(client_mac(), dhcp_server_mac(), vlan100(), kEtherTypeIpv6, ipv6);

        Decision host_decision = inspect_frame(frame, host_port(10), policy);
        CHECK(!host_decision.allowed());
        CHECK_EQ(static_cast<int>(host_decision.reason),
                 static_cast<int>(Reason::DhcpServerMessageFromUntrustedPort));

        Decision router_only_decision = inspect_frame(frame, router_port(1), policy);
        CHECK(!router_only_decision.allowed());
        CHECK_EQ(static_cast<int>(router_only_decision.reason),
                 static_cast<int>(Reason::DhcpServerMessageFromUntrustedPort));

        Decision server_decision = inspect_frame(frame, dhcp_server_port(2), policy);
        CHECK(server_decision.allowed());
        CHECK_EQ(static_cast<int>(server_decision.reason),
                 static_cast<int>(Reason::Permitted));
    }

    std::vector<uint8_t> wrong_duid{0x00, 0x01, 0x00, 0x01, 0x11, 0x22, 0x33, 0x44};
    std::vector<DhcpOptionSpec> wrong_options{server_id_option(wrong_duid)};
    std::vector<uint8_t> wrong_dhcp =
        build_dhcpv6(kDhcp6MessageAdvertise, 0x010203u, wrong_options);
    std::vector<uint8_t> wrong_udp = build_udp(kDhcp6ServerPort, kDhcp6ClientPort, wrong_dhcp);
    std::vector<uint8_t> wrong_ipv6 =
        build_ipv6(server_source, client_destination, 64, kProtoUdp, wrong_udp);
    std::vector<uint8_t> wrong_frame =
        build_ethernet(client_mac(), dhcp_server_mac(), vlan100(), kEtherTypeIpv6, wrong_ipv6);
    Decision mismatch = inspect_frame(wrong_frame, dhcp_server_port(), policy);
    CHECK(!mismatch.allowed());
    CHECK_EQ(static_cast<int>(mismatch.reason),
             static_cast<int>(Reason::DhcpServerIdMismatch));

    std::vector<DhcpOptionSpec> no_server_id;
    no_server_id.push_back(DhcpOptionSpec{kDhcp6OptionClientId, correct_duid});
    std::vector<uint8_t> no_id_dhcp =
        build_dhcpv6(kDhcp6MessageAdvertise, 0x010203u, no_server_id);
    std::vector<uint8_t> no_id_udp =
        build_udp(kDhcp6ServerPort, kDhcp6ClientPort, no_id_dhcp);
    std::vector<uint8_t> no_id_ipv6 =
        build_ipv6(server_source, client_destination, 64, kProtoUdp, no_id_udp);
    std::vector<uint8_t> no_id_frame =
        build_ethernet(client_mac(), dhcp_server_mac(), vlan100(), kEtherTypeIpv6, no_id_ipv6);
    Decision missing = inspect_frame(no_id_frame, dhcp_server_port(), policy);
    CHECK(!missing.allowed());
    CHECK_EQ(static_cast<int>(missing.reason),
             static_cast<int>(Reason::DhcpServerIdMissing));

    std::vector<uint8_t> untagged_frame =
        build_ethernet(client_mac(), dhcp_server_mac(), {}, kEtherTypeIpv6,
                       build_ipv6(server_source, client_destination, 64, kProtoUdp,
                                   build_udp(kDhcp6ServerPort, kDhcp6ClientPort,
                                             build_dhcpv6(kDhcp6MessageAdvertise, 1,
                                                           std::vector<DhcpOptionSpec>{
                                                               server_id_option(correct_duid)}))));
    Decision untagged = inspect_frame(untagged_frame, dhcp_server_port(), policy);
    CHECK(!untagged.allowed());
    CHECK_EQ(static_cast<int>(untagged.reason), static_cast<int>(Reason::VlanPolicyMissing));

    std::vector<uint8_t> reversed_udp =
        build_udp(kDhcp6ClientPort, kDhcp6ServerPort,
                  build_dhcpv6(kDhcp6MessageAdvertise, 1,
                               std::vector<DhcpOptionSpec>{server_id_option(correct_duid)}));
    std::vector<uint8_t> reversed_frame =
        build_ethernet(client_mac(), dhcp_server_mac(), vlan100(), kEtherTypeIpv6,
                       build_ipv6(server_source, client_destination, 64, kProtoUdp,
                                   reversed_udp));
    Decision reversed = inspect_frame(reversed_frame, dhcp_server_port(), policy);
    CHECK(!reversed.allowed());
    CHECK_EQ(static_cast<int>(reversed.reason),
             static_cast<int>(Reason::DhcpPortDirectionInvalid));

    std::vector<DhcpOptionSpec> solicit_options{
        DhcpOptionSpec{kDhcp6OptionClientId, correct_duid}};
    std::vector<uint8_t> solicit =
        build_dhcpv6(1, 0xABCDEFu, solicit_options);
    std::vector<uint8_t> solicit_udp =
        build_udp(kDhcp6ClientPort, kDhcp6ServerPort, solicit);
    std::vector<uint8_t> solicit_frame =
        build_ethernet(dhcp_server_mac(), client_mac(), vlan100(), kEtherTypeIpv6,
                       build_ipv6(client_destination, server_source, 64, kProtoUdp,
                                   solicit_udp));
    Decision solicit_decision = inspect_frame(solicit_frame, host_port(), policy);
    CHECK(solicit_decision.allowed());
    CHECK_EQ(static_cast<int>(solicit_decision.reason),
             static_cast<int>(Reason::Permitted));
}

void test_malformed_frames_rejected() {
    GuardPolicy policy = test_policy();

    std::vector<uint8_t> tiny_frame(10, 0);
    Decision tiny = inspect_frame(tiny_frame, host_port(), policy);
    CHECK(!tiny.allowed());
    CHECK_EQ(static_cast<int>(tiny.reason), static_cast<int>(Reason::MalformedFrame));

    std::vector<PioSpec> prefixes{whitelisted_pio()};
    std::vector<RdnssSpec> no_rdnss;
    std::vector<uint8_t> good_ra =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), {}, 255,
                       prefixes, no_rdnss);
    CHECK_EQ(good_ra[14], 0x60);
    good_ra[14] = 0x40;
    Decision bad_version = inspect_frame(good_ra, router_port(), policy);
    CHECK(!bad_version.allowed());
    CHECK_EQ(static_cast<int>(bad_version.reason),
             static_cast<int>(Reason::MalformedFrame));

    std::vector<uint8_t> option_zero_frame =
        build_ra_frame(router_mac(), parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), {}, 255,
                       prefixes, no_rdnss);
    CHECK_EQ(option_zero_frame[70], kIcmp6OptionPrefixInformation);
    option_zero_frame[71] = 0;
    Decision option_zero = inspect_frame(option_zero_frame, router_port(), policy);
    CHECK(!option_zero.allowed());
    CHECK_EQ(static_cast<int>(option_zero.reason),
             static_cast<int>(Reason::MalformedFrame));

    std::vector<uint8_t> bad_extension_payload = {kProtoIcmpv6, 255, 0, 0, 0, 0, 0, 0};
    std::vector<uint8_t> bad_extension_ipv6 = build_ipv6(
        parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), 255, kProtoHopByHop,
        bad_extension_payload);
    std::vector<uint8_t> bad_extension_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), {},
                        kEtherTypeIpv6, bad_extension_ipv6);
    Decision bad_extension = inspect_frame(bad_extension_frame, router_port(), policy);
    CHECK(!bad_extension.allowed());
    CHECK_EQ(static_cast<int>(bad_extension.reason),
             static_cast<int>(Reason::MalformedFrame));

    std::vector<uint8_t> truncated_ipv6(34, 0);
    truncated_ipv6[12] = 0x86;
    truncated_ipv6[13] = 0xDD;
    Decision truncated = inspect_frame(truncated_ipv6, router_port(), policy);
    CHECK(!truncated.allowed());
    CHECK_EQ(static_cast<int>(truncated.reason),
             static_cast<int>(Reason::MalformedFrame));

    std::vector<uint8_t> short_ra_payload(10, kIcmp6RouterAdvertisement);
    std::vector<uint8_t> short_ra_ipv6 = build_ipv6(
        parse_ipv6("fe80::1"), parse_ipv6("ff02::1"), 255, kProtoIcmpv6, short_ra_payload);
    std::vector<uint8_t> short_ra_frame =
        build_ethernet(mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac(), {},
                        kEtherTypeIpv6, short_ra_ipv6);
    Decision short_ra = inspect_frame(short_ra_frame, router_port(), policy);
    CHECK(!short_ra.allowed());
    CHECK_EQ(static_cast<int>(short_ra.reason), static_cast<int>(Reason::MalformedFrame));
}

void test_non_ipv6_passthrough() {
    GuardPolicy policy = test_policy();
    std::vector<uint8_t> ipv4_like_payload(20, 0x45);
    std::vector<uint8_t> frame =
        build_ethernet(client_mac(), router_mac(), {}, 0x0800, ipv4_like_payload);
    Decision decision = inspect_frame(frame, host_port(), policy);
    CHECK(decision.allowed());
    CHECK_EQ(static_cast<int>(decision.reason), static_cast<int>(Reason::NotIpv6));
    CHECK(!decision.frame.is_ipv6);
}

void test_helper_utilities() {
    std::vector<uint8_t> decoded = hex_decode("00:01:00:01:2A:3B");
    CHECK_EQ(decoded.size(), 6u);
    CHECK_EQ(decoded[0], 0x00);
    CHECK_EQ(decoded[1], 0x01);
    CHECK_EQ(decoded[4], 0x2A);
    CHECK_EQ(decoded[5], 0x3B);

    std::vector<uint8_t> duid = authorized_duid();
    std::string encoded = hex_encode(duid.data(), duid.size());
    CHECK(encoded == "000100012a3b4c5d00112233");

    CHECK(is_link_local_ipv6(parse_ipv6("fe80::1")));
    CHECK(is_link_local_ipv6(parse_ipv6("feBF::1")));
    CHECK(!is_link_local_ipv6(parse_ipv6("feC0::1")));
    CHECK(!is_link_local_ipv6(parse_ipv6("2001:db8::1")));

    Prefix6 allowed{parse_ipv6("2001:db8:100::"), 64};
    CHECK(allowed.contains(parse_ipv6("2001:db8:100::1"), 64));
    CHECK(allowed.contains(parse_ipv6("2001:db8:100::ffff"), 64));
    CHECK(!allowed.contains(parse_ipv6("2001:db8:101::1"), 64));
    CHECK(!allowed.contains(parse_ipv6("2001:db8::1"), 32));

    CHECK(std::string(reason_name(Reason::FragmentHeaderPresent)) == "FRAGMENT_HEADER_PRESENT");
    CHECK(std::string(reason_name(Reason::Permitted)) == "PERMITTED");
}

}  // namespace

struct TestCase {
    const char* name;
    void (*function)();
};

int main() {
    const std::vector<TestCase> tests = {
        {"wire constants match RFC numbers", test_wire_constants},
        {"compliant authorized RA with single VLAN and RDNSS", test_compliant_ra_authorized},
        {"compliant authorized RA over double 802.1Q tags", test_compliant_ra_double_vlan},
        {"compliant authorized DHCPv6 Advertise with matching DUID",
         test_compliant_dhcpv6_advertise},
        {"RA hidden behind IPv6 Fragment Header (atomic and second fragment)",
         test_fragment_hidden_ra_blocked},
        {"forged RA and Redirect on untrusted port are blocked",
         test_untrusted_port_ra_redirect_blocked},
        {"RA Hop Limit != 255 and non-link-local source blocked",
         test_ra_hoplimit_and_source_validation},
        {"RA/Redirect ICMPv6 checksum failures blocked", test_bad_checksums_blocked},
        {"Prefix Information whitelist containment enforced", test_prefix_whitelist_enforcement},
        {"forged/unauthorized RDNSS blocked", test_rdnss_enforcement},
        {"over-deep extension chain blocked, shallow chain permitted",
         test_extension_chain_depth},
        {"all standard extension header types and AH length encoding",
         test_all_extension_header_types_parsed},
        {"DHCPv6 Shield port role and Server-ID DUID exact match", test_dhcpv6_shield},
        {"malformed/truncated frames rejected", test_malformed_frames_rejected},
        {"non-IPv6 ethertype frames pass through", test_non_ipv6_passthrough},
        {"address/prefix/hex/reason helpers", test_helper_utilities},
    };

    for (const TestCase& test : tests) {
        std::cout << "[ RUN  ] " << test.name << '\n';
        test.function();
    }

    std::cout << "\n" << g_check_count << " assertions, " << g_failure_count
              << " failures\n";
    if (g_failure_count == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cout << "TESTS FAILED\n";
    return 1;
}
