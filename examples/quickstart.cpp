#include "vswitch/guard/guard.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace vswitch::guard;

namespace {

std::vector<uint8_t> read_frame(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    input.seekg(0, std::ios::end);
    std::streamoff size = input.tellg();
    input.seekg(0, std::ios::beg);
    std::vector<uint8_t> frame(static_cast<size_t>(size < 0 ? 0 : size));
    if (size > 0) {
        input.read(reinterpret_cast<char*>(frame.data()), size);
    }
    return frame;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: quickstart <raw-frame-file> [host|router|dhcp]\n";
        return 2;
    }

    GuardPolicy policy;
    policy.max_extension_headers = 8;
    policy.drop_fragment_headers = true;

    VlanPolicy vlan100;
    vlan100.vlan_id = 100;
    Prefix6 prefix;
    parse_ipv6_address("2001:db8:100::", prefix.addr);
    prefix.length = 64;
    vlan100.ra_prefix_whitelist.push_back(prefix);
    std::array<uint8_t, 16> dns{};
    parse_ipv6_address("2001:db8:100::53", dns);
    vlan100.authorized_rdnss.push_back(dns);
    vlan100.authorized_server_duids.push_back(hex_decode("000100012a3b4c5d00112233"));
    policy.vlans.push_back(vlan100);

    PortContext port{1, PortTrust::HostUntrusted};
    if (argc >= 3) {
        std::string role = argv[2];
        if (role == "router") {
            port.trust = PortTrust::RouterTrusted;
        } else if (role == "dhcp") {
            port.trust = PortTrust::DhcpServerTrusted;
        } else if (role != "host") {
            std::cerr << "unknown role '" << role << "'\n";
            return 2;
        }
    }

    std::vector<uint8_t> frame = read_frame(argv[1]);
    if (frame.empty()) {
        std::cerr << "failed to read frame from " << argv[1] << '\n';
        return 2;
    }

    Decision decision = inspect_frame(frame.data(), frame.size(), port, policy);
    std::cout << (decision.allowed() ? "PERMIT" : "DENY") << ' '
              << reason_name(decision.reason) << " - " << decision.detail << '\n';
    return decision.allowed() ? 0 : 1;
}
