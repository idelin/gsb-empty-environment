#ifndef SRV6_SID_HPP
#define SRV6_SID_HPP

#include "srv6/address.hpp"
#include "srv6/prefix_table.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace srv6 {

enum class BehaviorKind : std::uint8_t {
    End = 0,
    EndX,
    EndDt4,
    EndDt6,
    UN,
    HEncaps,
    HEncapsRed,
};

const char* toString(BehaviorKind kind) noexcept;

struct Behavior {
    BehaviorKind kind = BehaviorKind::End;

    // PSP / USP flavors (RFC 8986, RFC 9800).
    bool psp = false;
    bool usp = false;

    // End.X adjacency.
    Ipv6Address nexthop;
    std::uint32_t out_interface = 0;

    // End.DT4 / End.DT6 VRF identifier.
    std::uint32_t vrf = 0;

    // uN: number of Locator Block bits before the first 16-bit micro-segment.
    unsigned locator_bits = 32;

    // H.Encaps / H.Encaps.Red: forward path order S1, S2, ..., Sn.
    std::vector<Ipv6Address> segments;

    // Outer header fields used by H.Encaps / H.Encaps.Red.
    Ipv6Address outer_source;
    std::uint8_t hop_limit = 64;
    std::uint8_t traffic_class = 0;
    std::uint32_t flow_label = 0;
    std::uint16_t tag = 0;

    static Behavior end(bool psp = false, bool usp = false);
    static Behavior endX(const Ipv6Address& adjacency, std::uint32_t interface_id = 0,
                         bool psp = false, bool usp = false);
    static Behavior endDt4(std::uint32_t vrf);
    static Behavior endDt6(std::uint32_t vrf);
    static Behavior uN(unsigned locator_bits, bool psp = false, bool usp = false);
    static Behavior hEncaps(std::vector<Ipv6Address> forward_path);
    static Behavior hEncapsRed(std::vector<Ipv6Address> forward_path);

    Behavior withPsp() const;
    Behavior withUsp() const;

    bool isHeadend() const noexcept {
        return kind == BehaviorKind::HEncaps || kind == BehaviorKind::HEncapsRed;
    }
    bool isEndpoint() const noexcept { return !isHeadend(); }
};

struct SidEntry {
    Behavior behavior;
    unsigned prefix_len = 0;
};

class SidTable {
public:
    bool add(const Ipv6Address& prefix, unsigned prefix_len, Behavior behavior);
    bool add(const Ipv6Address& prefix, unsigned prefix_len, BehaviorKind kind);

    const SidEntry* lookup(const Ipv6Address& destination) const noexcept;

    std::size_t size() const noexcept { return table_.size(); }
    void clear() noexcept { table_.clear(); }

private:
    PrefixTable<16, SidEntry> table_;
};

struct Ipv4Route {
    Ipv4Address next_hop;
    std::uint32_t interface_id = 0;
};

struct Ipv6Route {
    Ipv6Address next_hop;
    std::uint32_t interface_id = 0;
};

struct Vrf {
    PrefixTable<4, Ipv4Route> ipv4;
    PrefixTable<16, Ipv6Route> ipv6;
};

class VrfTable {
public:
    Vrf& getOrCreate(std::uint32_t vrf_id);
    const Vrf* find(std::uint32_t vrf_id) const noexcept;
    bool contains(std::uint32_t vrf_id) const noexcept { return find(vrf_id) != nullptr; }
    std::size_t size() const noexcept { return vrfs_.size(); }

private:
    std::map<std::uint32_t, Vrf> vrfs_;
};

}  // namespace srv6

#endif  // SRV6_SID_HPP
