#ifndef SRV6_BUILDER_HPP
#define SRV6_BUILDER_HPP

#include "srv6/address.hpp"
#include "srv6/bytes.hpp"

#include <cstdint>
#include <vector>

namespace srv6 {

struct SrhSpec {
    // Segment List in wire order: index 0 is the last segment of the path.
    std::vector<Ipv6Address> segments;
    std::uint8_t next_header = 4;  // protocol after the SRH
    std::uint8_t segments_left = 0;
    std::uint8_t flags = 0;
    std::uint16_t tag = 0;
    Bytes tlvs;  // raw TLV bytes; padded to an 8-octet boundary automatically
};

// Serialize a Routing Type 4 header.  Last Entry is segments.size() - 1.
// The TLV area is padded with Pad1/PadN so the total length is a multiple of 8.
Bytes buildSrh(const SrhSpec& spec);

Bytes buildIpv6Header(std::uint8_t next_header, std::uint8_t hop_limit,
                      const Ipv6Address& source, const Ipv6Address& destination,
                      std::size_t payload_length);

// Convenience: IPv6 header followed by `payload`.
Bytes buildIpv6Packet(std::uint8_t next_header, std::uint8_t hop_limit,
                      const Ipv6Address& source, const Ipv6Address& destination,
                      const Bytes& payload);

}  // namespace srv6

#endif  // SRV6_BUILDER_HPP
