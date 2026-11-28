#ifndef SRV6_ROUTER_HPP
#define SRV6_ROUTER_HPP

#include "srv6/address.hpp"
#include "srv6/packet.hpp"
#include "srv6/sid.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace srv6 {

struct Outcome {
    enum class Kind : std::uint8_t {
        Forward = 0,
        Deliver,
        Drop,
    };

    Kind kind = Kind::Drop;
    Ipv6Address next_hop;
    Ipv4Address next_hop4;
    bool next_hop_is_ipv4 = false;
    std::uint32_t out_interface = 0;
    std::uint8_t upper_layer_protocol = 0;

    bool time_exceeded = false;
    std::uint8_t icmp_version = 6;
    std::uint8_t icmp_type = 0;
    std::uint8_t icmp_code = 0;

    ErrorCode error = ErrorCode::None;
    std::string detail;

    bool forwarded() const noexcept { return kind == Kind::Forward; }
    bool delivered() const noexcept { return kind == Kind::Deliver; }
    bool dropped() const noexcept { return kind == Kind::Drop; }
};

// A single SRv6 router / dataplane instance.
//
// process() mutates the packet in place (Segments Left, Destination Address,
// Hop Limit, SRH removal, decapsulation) and returns where the packet should go
// next.  The caller is responsible for the link-layer hop; next_hop / nexthop4
// carry the resolved neighbour from the configured FIB or adjacency.
class Router {
public:
    Router() = default;

    SidTable& sidTable() noexcept { return sids_; }
    const SidTable& sidTable() const noexcept { return sids_; }

    VrfTable& vrfTable() noexcept { return vrfs_; }
    const VrfTable& vrfTable() const noexcept { return vrfs_; }

    PrefixTable<16, Ipv6Route>& globalFib() noexcept { return global_fib_; }
    const PrefixTable<16, Ipv6Route>& globalFib() const noexcept { return global_fib_; }

    void addLocalAddress(const Ipv6Address& address);

    // When true (default), a packet whose destination has no explicit FIB
    // entry is treated as directly connected and forwarded to that address.
    // VRF lookups never use this fallback.
    void setDirectForwarding(bool enabled) noexcept { direct_forwarding_ = enabled; }
    bool directForwarding() const noexcept { return direct_forwarding_; }

    Outcome process(Packet& packet) const;

    // Execute H.Encaps / H.Encaps.Red on an inner IPv4 or IPv6 packet.
    Outcome encapsulate(Packet& inner, const Behavior& behavior) const;

private:
    Outcome execute(const SidEntry& entry, Packet& packet, const ParsedPacket& parsed) const;
    Outcome doEnd(const Behavior& behavior, Packet& packet, const ParsedPacket& parsed) const;
    Outcome doUN(const Behavior& behavior, Packet& packet, const ParsedPacket& parsed) const;
    Outcome doDecapsulate(const Behavior& behavior, Packet& packet,
                          const ParsedPacket& parsed) const;
    Outcome doEncapsulate(const Behavior& behavior, Packet& packet) const;

    Outcome forwardTo(const Ipv6Address& destination) const;
    Outcome forwardAfterEnd(const Behavior& behavior, const Ipv6Address& destination) const;

    SidTable sids_;
    VrfTable vrfs_;
    PrefixTable<16, Ipv6Route> global_fib_;
    std::vector<Ipv6Address> local_addresses_;
    bool direct_forwarding_ = true;
};

}  // namespace srv6

#endif  // SRV6_ROUTER_HPP
