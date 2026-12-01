#include "vswitch/guard/guard.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace vswitch::guard;

namespace {

struct CliOptions {
    PortTrust trust = PortTrust::HostUntrusted;
    uint32_t port_id = 1;
    uint32_t max_extension_headers = kDefaultMaxExtensionHeaders;
    uint16_t vlan_id = 0;
    bool verbose = false;
    std::vector<Prefix6> prefixes;
    std::vector<std::array<uint8_t, 16>> dns_servers;
    std::vector<std::vector<uint8_t>> server_duids;
    std::vector<std::string> frame_files;
};

void print_usage(std::ostream& output, const char* program) {
    output << "Usage: " << program << " [options] <raw-frame-file> [raw-frame-file...]\n"
           << "Options:\n"
           << "  --role {host|router|dhcp}   ingress port trust role (default: host)\n"
           << "  --port-id <id>              ingress port identifier (default: 1)\n"
           << "  --max-ext <n>               maximum extension header depth (default: 8)\n"
           << "  --vlan <id>                 VLAN id for the policy entry (default: 0)\n"
           << "  --prefix <addr>/<len>       authorized RA prefix, repeatable\n"
           << "  --dns <ipv6>                authorized RDNSS server, repeatable\n"
           << "  --duid <hex>                authorized DHCPv6 server DUID, repeatable\n"
           << "  --verbose                   print parsed frame summary\n"
           << "  --help                      show this help\n";
}

bool parse_prefix_spec(const std::string& spec, Prefix6& prefix) {
    size_t slash = spec.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= spec.size()) {
        return false;
    }
    std::string address_text = spec.substr(0, slash);
    int prefix_length = 0;
    for (size_t index = slash + 1; index < spec.size(); ++index) {
        char digit = spec[index];
        if (digit < '0' || digit > '9') {
            return false;
        }
        prefix_length = prefix_length * 10 + (digit - '0');
        if (prefix_length > 128) {
            return false;
        }
    }
    prefix.length = static_cast<uint8_t>(prefix_length);
    return parse_ipv6_address(address_text, prefix.addr);
}

std::vector<uint8_t> read_file_bytes(const std::string& path, bool& ok) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        ok = false;
        return {};
    }
    input.seekg(0, std::ios::end);
    std::streamoff size = input.tellg();
    if (size < 0) {
        ok = false;
        return {};
    }
    input.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (size > 0) {
        input.read(reinterpret_cast<char*>(data.data()), size);
        if (static_cast<std::streamoff>(input.gcount()) != size) {
            ok = false;
            return {};
        }
    }
    ok = true;
    return data;
}

void print_frame_summary(const FrameReport& report) {
    std::cout << "    vlan=" << report.effective_vlan << " ethertype=0x" << std::hex
              << report.ethertype << std::dec;
    if (report.is_ipv6) {
        std::cout << " ipv6-hl=" << static_cast<int>(report.hop_limit)
                  << " first-nh=" << static_cast<int>(report.first_next_header)
                  << " final-nh=" << static_cast<int>(report.final_next_header)
                  << " ext-headers=" << report.extension_headers.size()
                  << " fragment=" << (report.has_fragment_header ? 1 : 0);
        if (report.is_icmpv6) {
            std::cout << " icmp-type=" << static_cast<int>(report.icmp_type);
        }
        if (report.is_udp) {
            std::cout << " udp=" << report.udp_source_port << "->"
                      << report.udp_destination_port;
        }
        if (report.ra.has_value()) {
            std::cout << " ra-prefixes=" << report.ra->prefixes.size()
                      << " rdnss=" << report.ra->rdnss.size()
                      << " checksum-ok=" << (report.ra->checksum_valid ? 1 : 0);
        }
        if (report.dhcpv6.has_value()) {
            std::cout << " dhcp-type=" << static_cast<int>(report.dhcpv6->message_type)
                      << " options=" << report.dhcpv6->options.size();
        }
    }
    std::cout << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    CliOptions options;

    auto require_value = [&](int& index, const char* option) -> std::string {
        if (index + 1 >= argc) {
            std::cerr << "error: option " << option << " requires a value\n";
            std::exit(2);
        }
        ++index;
        return std::string(argv[index]);
    };

    for (int index = 1; index < argc; ++index) {
        std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            print_usage(std::cout, argv[0]);
            return 0;
        }
        if (argument == "--verbose") {
            options.verbose = true;
        } else if (argument == "--role") {
            std::string value = require_value(index, "--role");
            if (value == "host") {
                options.trust = PortTrust::HostUntrusted;
            } else if (value == "router") {
                options.trust = PortTrust::RouterTrusted;
            } else if (value == "dhcp") {
                options.trust = PortTrust::DhcpServerTrusted;
            } else {
                std::cerr << "error: invalid --role '" << value << "'\n";
                return 2;
            }
        } else if (argument == "--port-id") {
            options.port_id = static_cast<uint32_t>(std::stoul(require_value(index, "--port-id")));
        } else if (argument == "--max-ext") {
            options.max_extension_headers =
                static_cast<uint32_t>(std::stoul(require_value(index, "--max-ext")));
        } else if (argument == "--vlan") {
            options.vlan_id = static_cast<uint16_t>(std::stoul(require_value(index, "--vlan")));
        } else if (argument == "--prefix") {
            Prefix6 prefix;
            if (!parse_prefix_spec(require_value(index, "--prefix"), prefix)) {
                std::cerr << "error: invalid --prefix specification (expected addr/length)\n";
                return 2;
            }
            options.prefixes.push_back(prefix);
        } else if (argument == "--dns") {
            std::array<uint8_t, 16> server{};
            if (!parse_ipv6_address(require_value(index, "--dns"), server)) {
                std::cerr << "error: invalid IPv6 address for --dns\n";
                return 2;
            }
            options.dns_servers.push_back(server);
        } else if (argument == "--duid") {
            options.server_duids.push_back(hex_decode(require_value(index, "--duid")));
        } else if (argument.rfind("--", 0) == 0) {
            std::cerr << "error: unknown option '" << argument << "'\n";
            print_usage(std::cerr, argv[0]);
            return 2;
        } else {
            options.frame_files.push_back(argument);
        }
    }

    if (options.frame_files.empty()) {
        print_usage(std::cerr, argv[0]);
        return 2;
    }

    GuardPolicy policy;
    policy.max_extension_headers = options.max_extension_headers;
    VlanPolicy vlan_policy;
    vlan_policy.vlan_id = options.vlan_id;
    vlan_policy.ra_prefix_whitelist = std::move(options.prefixes);
    vlan_policy.authorized_rdnss = std::move(options.dns_servers);
    vlan_policy.authorized_server_duids = std::move(options.server_duids);
    policy.vlans.push_back(std::move(vlan_policy));

    PortContext port;
    port.port_id = options.port_id;
    port.trust = options.trust;

    int denied_count = 0;
    int io_error_count = 0;
    for (const std::string& path : options.frame_files) {
        bool read_ok = false;
        std::vector<uint8_t> frame = read_file_bytes(path, read_ok);
        if (!read_ok) {
            std::cerr << path << ": failed to read raw frame file\n";
            ++io_error_count;
            continue;
        }
        Decision decision = inspect_frame(frame, port, policy);
        std::cout << path << ": " << (decision.allowed() ? "PERMIT" : "DENY") << ' '
                  << reason_name(decision.reason) << " - " << decision.detail << '\n';
        if (options.verbose) {
            print_frame_summary(decision.frame);
        }
        if (!decision.allowed()) {
            ++denied_count;
        }
    }

    if (io_error_count > 0) {
        return 2;
    }
    return denied_count == 0 ? 0 : 1;
}
