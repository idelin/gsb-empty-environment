#ifndef SRV6_ICMP_HPP
#define SRV6_ICMP_HPP

#include "srv6/address.hpp"
#include "srv6/bytes.hpp"
#include "srv6/packet.hpp"

#include <cstddef>

namespace srv6 {

// Build an ICMPv6 Time Exceeded message (Type 3, Code 0) inside an IPv6
// header.  `invoking_packet` is quoted as-is (up to max_quote octets, default
// 1232 so the result fits the IPv6 minimum MTU).  The checksum covers the
// ICMPv6 pseudo-header.
Bytes buildIcmpv6TimeExceeded(const Packet& invoking_packet,
                              const Ipv6Address& source,
                              const Ipv6Address& destination,
                              std::size_t max_quote = 1232u);

// Validate the checksum of an IPv6 packet whose upper-layer protocol is
// ICMPv6 (58).  Returns false for non-ICMPv6 or malformed packets.
bool verifyIcmpv6Checksum(const Packet& packet);

}  // namespace srv6

#endif  // SRV6_ICMP_HPP
