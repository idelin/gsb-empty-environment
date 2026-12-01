#ifndef MPGRE_PREFIX_HPP
#define MPGRE_PREFIX_HPP

#include <array>
#include <cstdint>
#include <string>

namespace mpgre {

struct Ipv4Prefix {
    std::uint32_t address = 0; // host-order, network bytes in the high octets
    std::uint8_t prefixLength = 0; // 0..32
};

struct Ipv6Prefix {
    std::array<std::uint8_t, 16> address{}; // network byte order
    std::uint8_t prefixLength = 0; // 0..128
};

// Strict dotted-quad parser. Returns false on anything that is not exactly
// four decimal octets in [0,255].
bool parseIpv4Address(const std::string& text, std::uint32_t& address);

// Strict RFC 5952-ish IPv6 parser supporting "::" compression and an
// optional trailing dotted-quad (IPv4-mapped notation).
bool parseIpv6Address(const std::string& text, std::array<std::uint8_t, 16>& address);

// Parses "a.b.c.d/nn" or an address without a prefix length (host route).
bool parseIpv4Prefix(const std::string& text, Ipv4Prefix& prefix);
bool parseIpv6Prefix(const std::string& text, Ipv6Prefix& prefix);

bool ipv4PrefixContains(const Ipv4Prefix& prefix, std::uint32_t address);
bool ipv6PrefixContains(const Ipv6Prefix& prefix,
                        const std::array<std::uint8_t, 16>& address);

} // namespace mpgre

#endif // MPGRE_PREFIX_HPP
