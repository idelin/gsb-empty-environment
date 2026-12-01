#ifndef MPGRE_AUTHORITY_HPP
#define MPGRE_AUTHORITY_HPP

#include "mpgre/protocol.hpp"
#include "mpgre/prefix.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mpgre {

// One authorized GRE tunnel endpoint: the 32-bit GRE Key bound to the
// outer IPv4 source address and to a tenant VRF. A packet whose
// (outer_src_ip, gre_key) pair is absent here is rejected even if its GRE
// checksum is valid, which blocks outer-IP spoofing into another tenant.
struct TunnelBinding {
    std::uint32_t outerSourceIp = 0; // host byte order
    std::uint32_t greKey = 0;        // host byte order
    std::uint32_t vrfId = kNoVrf;
    bool trustedPeer = false;
};

// A tenant/VRF: the MPLS VPN labels allocated to it and the source prefixes
// its inner packets are allowed to use.
struct Tenant {
    std::uint32_t vrfId = kNoVrf;
    std::string name;
    std::vector<std::uint32_t> vpnLabels; // 20-bit label values
    std::vector<Ipv4Prefix> sourcePrefixesV4;
    std::vector<Ipv6Prefix> sourcePrefixesV6;
};

// Configuration-time authorization database. Build it once, then share it
// with one or more Verifier instances (it is only read during verification).
class Authority {
public:
    bool addTenant(std::uint32_t vrfId, std::string name = {});

    // Registers a 20-bit VPN label for a VRF. Reserved labels (0..15) and
    // labels already owned by another VRF are rejected.
    bool addVpnLabel(std::uint32_t vrfId, std::uint32_t label);

    // Parses and adds a "a.b.c.d/nn" source prefix for the VRF.
    bool addSourcePrefixV4(std::uint32_t vrfId, const std::string& cidr);
    bool addSourcePrefixV6(std::uint32_t vrfId, const std::string& cidr);

    // Binds (outer source IP, GRE key) to an existing tenant VRF.
    bool addTunnel(std::uint32_t outerSourceIp, std::uint32_t greKey,
                   std::uint32_t vrfId, bool trustedPeer = false);

    // String-address convenience wrapper around addTunnel.
    bool addTunnelByAddress(const std::string& sourceIpText,
                            std::uint32_t greKey, std::uint32_t vrfId,
                            bool trustedPeer = false);

    const Tenant* findTenant(std::uint32_t vrfId) const;
    const TunnelBinding* findTunnel(std::uint32_t outerSourceIp,
                                    std::uint32_t greKey) const;

    // Returns the owning VRF of a registered VPN label, or kNoVrf when the
    // label is an unregistered transport label.
    std::uint32_t labelOwner(std::uint32_t label) const;

    // Checks an inner source address (family 4 or 6) against the VRF prefixes.
    bool sourceAllowed(std::uint32_t vrfId, std::uint8_t family,
                       const std::uint8_t* sourceBytes) const;

    std::size_t tenantCount() const;
    std::size_t tunnelCount() const;

private:
    std::map<std::uint32_t, Tenant> tenants_;
    std::map<std::uint64_t, TunnelBinding> tunnels_;
    std::map<std::uint32_t, std::uint32_t> labelOwners_;
};

// Combines an IPv4 address and GRE key into the tunnel map key.
inline std::uint64_t tunnelMapKey(std::uint32_t outerSourceIp,
                                  std::uint32_t greKey) {
    return (static_cast<std::uint64_t>(outerSourceIp) << 32) |
           static_cast<std::uint64_t>(greKey);
}

} // namespace mpgre

#endif // MPGRE_AUTHORITY_HPP
