#include "srv6/sid.hpp"

#include <utility>

namespace srv6 {

const char* toString(BehaviorKind kind) noexcept {
    switch (kind) {
        case BehaviorKind::End:
            return "End";
        case BehaviorKind::EndX:
            return "End.X";
        case BehaviorKind::EndDt4:
            return "End.DT4";
        case BehaviorKind::EndDt6:
            return "End.DT6";
        case BehaviorKind::UN:
            return "uN";
        case BehaviorKind::HEncaps:
            return "H.Encaps";
        case BehaviorKind::HEncapsRed:
            return "H.Encaps.Red";
    }
    return "unknown";
}

Behavior Behavior::end(bool psp, bool usp) {
    Behavior behavior;
    behavior.kind = BehaviorKind::End;
    behavior.psp = psp;
    behavior.usp = usp;
    return behavior;
}

Behavior Behavior::endX(const Ipv6Address& adjacency, std::uint32_t interface_id, bool psp,
                        bool usp) {
    Behavior behavior;
    behavior.kind = BehaviorKind::EndX;
    behavior.nexthop = adjacency;
    behavior.out_interface = interface_id;
    behavior.psp = psp;
    behavior.usp = usp;
    return behavior;
}

Behavior Behavior::endDt4(std::uint32_t vrf_id) {
    Behavior behavior;
    behavior.kind = BehaviorKind::EndDt4;
    behavior.vrf = vrf_id;
    return behavior;
}

Behavior Behavior::endDt6(std::uint32_t vrf_id) {
    Behavior behavior;
    behavior.kind = BehaviorKind::EndDt6;
    behavior.vrf = vrf_id;
    return behavior;
}

Behavior Behavior::uN(unsigned locator_bits, bool psp, bool usp) {
    Behavior behavior;
    behavior.kind = BehaviorKind::UN;
    behavior.locator_bits = locator_bits;
    behavior.psp = psp;
    behavior.usp = usp;
    return behavior;
}

Behavior Behavior::hEncaps(std::vector<Ipv6Address> forward_path) {
    Behavior behavior;
    behavior.kind = BehaviorKind::HEncaps;
    behavior.segments = std::move(forward_path);
    return behavior;
}

Behavior Behavior::hEncapsRed(std::vector<Ipv6Address> forward_path) {
    Behavior behavior;
    behavior.kind = BehaviorKind::HEncapsRed;
    behavior.segments = std::move(forward_path);
    return behavior;
}

Behavior Behavior::withPsp() const {
    Behavior copy = *this;
    copy.psp = true;
    return copy;
}

Behavior Behavior::withUsp() const {
    Behavior copy = *this;
    copy.usp = true;
    return copy;
}

bool SidTable::add(const Ipv6Address& prefix, unsigned prefix_len, Behavior behavior) {
    SidEntry entry;
    entry.behavior = std::move(behavior);
    entry.prefix_len = prefix_len;
    return table_.insert(prefix.data, prefix_len, std::move(entry));
}

bool SidTable::add(const Ipv6Address& prefix, unsigned prefix_len, BehaviorKind kind) {
    Behavior behavior;
    behavior.kind = kind;
    return add(prefix, prefix_len, std::move(behavior));
}

const SidEntry* SidTable::lookup(const Ipv6Address& destination) const noexcept {
    return table_.lookup(destination.data);
}

Vrf& VrfTable::getOrCreate(std::uint32_t vrf_id) {
    return vrfs_.try_emplace(vrf_id).first->second;
}

const Vrf* VrfTable::find(std::uint32_t vrf_id) const noexcept {
    const auto it = vrfs_.find(vrf_id);
    return (it == vrfs_.end()) ? nullptr : &it->second;
}

}  // namespace srv6
