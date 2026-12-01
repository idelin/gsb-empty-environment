// Command-line front-end for the mpgre verification library.
//
// Usage:
//   mpgre_check [--config tunnel.conf] <packet.raw>
//
// The packet file contains one raw IPv4 packet (no Ethernet/L2 header).
// Without --config the tool runs structural-only checks (strict GRE/MPLS/
// inner parsing, depth, reserved labels, nested tunnels) without tenant
// authorization or source-prefix binding. A config file enables the full
// (stateful replay-capable) policy:
//
//   tenant 100 tenant-a
//   label 100 1001
//   prefix4 100 10.0.0.0/24
//   prefix6 100 2001:db8::/64
//   tunnel 198.51.100.1 0x11223344 100
//   max-depth 8

#include "mpgre/mpgre.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

bool parseNumber(const std::string& text, std::uint32_t& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(text.c_str(), &end, 0);
    if (end == text.c_str() || *end != '\0' || parsed > 0xFFFFFFFFUL) {
        return false;
    }
    value = static_cast<std::uint32_t>(parsed);
    return true;
}

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size < 0) {
        return {};
    }
    input.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    if (size > 0) {
        input.read(reinterpret_cast<char*>(data.data()), size);
        if (!input) {
            return {};
        }
    }
    return data;
}

bool loadConfig(const std::string& path, mpgre::Authority& authority,
                mpgre::Policy& policy) {
    std::ifstream config(path);
    if (!config) {
        std::fprintf(stderr, "mpgre_check: cannot open config '%s'\n",
                     path.c_str());
        return false;
    }
    std::string line;
    while (std::getline(config, line)) {
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) {
            line.erase(hash);
        }
        std::istringstream stream(line);
        std::string keyword;
        if (!(stream >> keyword)) {
            continue;
        }
        if (keyword == "tenant") {
            std::uint32_t vrf = 0;
            if (!(stream >> vrf)) {
                std::fprintf(stderr, "config: bad tenant line: %s\n",
                             line.c_str());
                return false;
            }
            std::string name;
            std::getline(stream, name);
            if (!authority.addTenant(vrf, name.empty() ? std::string{}
                                                       : name.substr(1))) {
                std::fprintf(stderr, "config: cannot add tenant %u\n", vrf);
                return false;
            }
        } else if (keyword == "label") {
            std::uint32_t vrf = 0;
            std::uint32_t label = 0;
            std::string labelText;
            if (!(stream >> vrf >> labelText) || !parseNumber(labelText, label) ||
                !authority.addVpnLabel(vrf, label)) {
                std::fprintf(stderr, "config: bad label line: %s\n",
                             line.c_str());
                return false;
            }
        } else if (keyword == "prefix4") {
            std::uint32_t vrf = 0;
            std::string cidr;
            if (!(stream >> vrf >> cidr) ||
                !authority.addSourcePrefixV4(vrf, cidr)) {
                std::fprintf(stderr, "config: bad prefix4 line: %s\n",
                             line.c_str());
                return false;
            }
        } else if (keyword == "prefix6") {
            std::uint32_t vrf = 0;
            std::string cidr;
            if (!(stream >> vrf >> cidr) ||
                !authority.addSourcePrefixV6(vrf, cidr)) {
                std::fprintf(stderr, "config: bad prefix6 line: %s\n",
                             line.c_str());
                return false;
            }
        } else if (keyword == "tunnel") {
            std::string sourceText;
            std::string keyText;
            std::uint32_t vrf = 0;
            std::string trustText;
            if (!(stream >> sourceText >> keyText >> vrf)) {
                std::fprintf(stderr, "config: bad tunnel line: %s\n",
                             line.c_str());
                return false;
            }
            std::uint32_t key = 0;
            const bool trusted = static_cast<bool>(stream >> trustText) &&
                                 (trustText == "trusted" || trustText == "1");
            if (!parseNumber(keyText, key) ||
                !authority.addTunnelByAddress(sourceText, key, vrf, trusted)) {
                std::fprintf(stderr, "config: bad tunnel line: %s\n",
                             line.c_str());
                return false;
            }
        } else if (keyword == "max-depth") {
            std::uint32_t depth = 0;
            if (!(stream >> depth) || depth == 0 || depth > 255) {
                std::fprintf(stderr, "config: bad max-depth line: %s\n",
                             line.c_str());
                return false;
            }
            policy.maxLabelDepth = static_cast<std::uint8_t>(depth);
        } else {
            std::fprintf(stderr, "config: unknown keyword '%s'\n",
                         keyword.c_str());
            return false;
        }
    }
    return true;
}

void printSummary(const mpgre::VerificationResult& result) {
    const mpgre::ParsedPacket& packet = result.packet;
    std::printf("outer_src=%u outer_dst=%u outer_proto=%u len=%u\n",
                packet.outerSourceIp, packet.outerDestinationIp,
                static_cast<unsigned>(packet.outerProtocol),
                static_cast<unsigned>(packet.outerTotalLength));
    std::printf("gre flags=0x%04x proto=0x%04x C=%d K=%d S=%d",
                static_cast<unsigned>(packet.greFlags),
                static_cast<unsigned>(packet.greProtocol), packet.greC ? 1 : 0,
                packet.greK ? 1 : 0, packet.greS ? 1 : 0);
    if (packet.greK) {
        std::printf(" key=0x%08x", packet.greKey);
    }
    if (packet.greS) {
        std::printf(" seq=%u", packet.greSequence);
    }
    std::printf(" gre_hdr=%zu\n", packet.greHeaderLength);
    for (std::size_t i = 0; i < packet.labels.size(); ++i) {
        const mpgre::MplsLabel& label = packet.labels[i];
        std::printf("  label[%zu] value=%u tc=%u ttl=%u bottom=%d offset=%zu\n",
                    i, label.label, static_cast<unsigned>(label.tc),
                    static_cast<unsigned>(label.ttl), label.bottom ? 1 : 0,
                    label.offset);
    }
    if (packet.innerVersion != 0) {
        std::printf("inner_version=%u family=%u total=%u\n",
                    static_cast<unsigned>(packet.innerVersion),
                    static_cast<unsigned>(packet.innerSourceFamily),
                    static_cast<unsigned>(packet.innerTotalLength));
    }
    if (packet.matchedVrf != mpgre::kNoVrf) {
        std::printf("matched_vrf=%u bottom_vpn_label=%u\n", packet.matchedVrf,
                    packet.bottomVpnLabel);
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string configPath;
    std::string packetPath;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--config" && i + 1 < argc) {
            configPath = argv[++i];
        } else if (argument == "--help" || argument == "-h") {
            std::printf("usage: mpgre_check [--config <file>] <packet.raw>\n");
            return 0;
        } else if (packetPath.empty()) {
            packetPath = argument;
        } else {
            std::fprintf(stderr, "mpgre_check: unexpected argument '%s'\n",
                         argument.c_str());
            return 1;
        }
    }
    if (packetPath.empty()) {
        std::fprintf(stderr, "usage: mpgre_check [--config <file>] <packet.raw>\n");
        return 1;
    }

    mpgre::Authority authority;
    mpgre::Policy policy;
    if (!configPath.empty()) {
        if (!loadConfig(configPath, authority, policy)) {
            return 1;
        }
    } else {
        // Structural-only audit when no authorization database is supplied.
        policy.requireGreKey = false;
        policy.enforceVpnLabelRegistry = false;
        policy.verifyInnerSourcePrefix = false;
    }

    const std::vector<std::uint8_t> packet = readFile(packetPath);
    if (packet.empty()) {
        std::fprintf(stderr, "mpgre_check: cannot read packet from '%s'\n",
                     packetPath.c_str());
        return 1;
    }

    mpgre::Verifier verifier(authority, policy);
    const mpgre::VerificationResult result = verifier.verify(packet);
    printSummary(result);

    if (result.ok()) {
        std::printf("VERDICT: ACCEPT\n");
        return 0;
    }
    std::printf("VERDICT: REJECT %s\n", mpgre::errorString(result.error));
    if (!result.message.empty()) {
        std::printf("reason: %s\n", result.message.c_str());
    }
    return 2;
}
