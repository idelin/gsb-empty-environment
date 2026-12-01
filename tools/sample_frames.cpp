#include "frame_builder.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace vswitch::guard;
using namespace framefactory;

namespace {

bool write_sample(const std::string& directory, const std::string& name,
                  const std::vector<uint8_t>& bytes) {
    std::string path = directory + "/" + name;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "cannot write " << path << '\n';
        return false;
    }
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.close();
    std::cout << "wrote " << path << " (" << bytes.size() << " bytes)\n";
    return static_cast<bool>(output);
}

std::vector<VlanSpec> vlan100_tags() {
    std::vector<VlanSpec> tags;
    tags.push_back(VlanSpec{kEtherTypeVlan, 100});
    return tags;
}

}  // namespace

int main(int argc, char** argv) {
    std::string directory = (argc > 1) ? std::string(argv[1]) : std::string("samples");

    std::array<uint8_t, 6> router_mac_address = mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x01);
    std::array<uint8_t, 6> client_mac_address = mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x02);
    std::array<uint8_t, 6> server_mac_address = mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x03);
    std::array<uint8_t, 16> router_source = parse_ipv6("fe80::1");
    std::array<uint8_t, 16> all_nodes = parse_ipv6("ff02::1");
    std::array<uint8_t, 16> server_source = parse_ipv6("fe80::3");
    std::array<uint8_t, 16> client_destination = parse_ipv6("fe80::2");

    PioSpec authorized_pio;
    authorized_pio.prefix_length = 64;
    authorized_pio.flags = 0xC0;
    authorized_pio.prefix = parse_ipv6("2001:db8:100::");
    std::vector<PioSpec> prefixes{authorized_pio};

    RdnssSpec authorized_rdnss;
    authorized_rdnss.servers.push_back(parse_ipv6("2001:db8:100::53"));
    std::vector<RdnssSpec> rdnss{authorized_rdnss};
    std::vector<RdnssSpec> no_rdnss;

    std::vector<uint8_t> ra_ok = build_ra_frame(router_mac_address, router_source, all_nodes,
                                               vlan100_tags(), 255, prefixes, rdnss);
    if (!write_sample(directory, "ra_ok.bin", ra_ok)) {
        return 1;
    }

    std::vector<uint8_t> ra_bad_hop_limit = build_ra_frame(
        router_mac_address, router_source, all_nodes, vlan100_tags(), 64, prefixes, rdnss);
    if (!write_sample(directory, "ra_bad_hoplimit.bin", ra_bad_hop_limit)) {
        return 1;
    }

    std::vector<uint8_t> ra_message =
        build_ra(router_source, all_nodes, 64, 0, 1800, prefixes, no_rdnss);
    std::vector<uint8_t> fragment_header =
        build_fragment_header(kProtoIcmpv6, 0, false, 0xCAFE1234u);
    std::vector<uint8_t> fragmented_payload;
    fragmented_payload.insert(fragmented_payload.end(), fragment_header.begin(),
                               fragment_header.end());
    fragmented_payload.insert(fragmented_payload.end(), ra_message.begin(), ra_message.end());
    std::vector<uint8_t> fragmented_ipv6 =
        build_ipv6(router_source, all_nodes, 255, kProtoFragment, fragmented_payload);
    std::vector<uint8_t> ra_fragment = build_ethernet(
        mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac_address, vlan100_tags(),
        kEtherTypeIpv6, fragmented_ipv6);
    if (!write_sample(directory, "ra_fragment.bin", ra_fragment)) {
        return 1;
    }

    std::vector<uint8_t> deep_chain_types;
    for (unsigned index = 0; index < 12; ++index) {
        deep_chain_types.push_back(kProtoDestOptions);
    }
    std::vector<uint8_t> deep_payload =
        chain_extensions(deep_chain_types, kProtoIcmpv6, ra_message);
    std::vector<uint8_t> deep_ipv6 =
        build_ipv6(router_source, all_nodes, 255, kProtoDestOptions, deep_payload);
    std::vector<uint8_t> ra_deep = build_ethernet(
        mac(0x33, 0x33, 0x00, 0x00, 0x00, 0x01), router_mac_address, vlan100_tags(),
        kEtherTypeIpv6, deep_ipv6);
    if (!write_sample(directory, "ra_deep_chain.bin", ra_deep)) {
        return 1;
    }

    std::vector<uint8_t> duid = authorized_duid();
    std::vector<DhcpOptionSpec> server_options{server_id_option(duid)};
    std::vector<uint8_t> advertise =
        build_dhcpv6(kDhcp6MessageAdvertise, 0x123456u, server_options);
    std::vector<uint8_t> advertise_udp =
        build_udp(kDhcp6ServerPort, kDhcp6ClientPort, advertise);
    std::vector<uint8_t> advertise_ipv6 =
        build_ipv6(server_source, client_destination, 64, kProtoUdp, advertise_udp);
    std::vector<uint8_t> dhcp_ok = build_ethernet(client_mac_address, server_mac_address,
                                                  vlan100_tags(), kEtherTypeIpv6,
                                                  advertise_ipv6);
    if (!write_sample(directory, "dhcp_advertise_ok.bin", dhcp_ok)) {
        return 1;
    }

    std::vector<uint8_t> wrong_duid{0x00, 0x01, 0x00, 0x01, 0xDE, 0xAD, 0xBE, 0xEF};
    std::vector<DhcpOptionSpec> wrong_options{server_id_option(wrong_duid)};
    std::vector<uint8_t> wrong_advertise =
        build_dhcpv6(kDhcp6MessageAdvertise, 0x123456u, wrong_options);
    std::vector<uint8_t> wrong_udp =
        build_udp(kDhcp6ServerPort, kDhcp6ClientPort, wrong_advertise);
    std::vector<uint8_t> wrong_ipv6 =
        build_ipv6(server_source, client_destination, 64, kProtoUdp, wrong_udp);
    std::vector<uint8_t> dhcp_wrong_duid = build_ethernet(
        client_mac_address, server_mac_address, vlan100_tags(), kEtherTypeIpv6, wrong_ipv6);
    if (!write_sample(directory, "dhcp_advertise_wrong_duid.bin", dhcp_wrong_duid)) {
        return 1;
    }

    std::cout << "sample generation complete\n";
    return 0;
}
