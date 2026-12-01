#include "zns/zone.hpp"

namespace zns {

const char* zoneStateName(ZoneState state) noexcept {
    switch (state) {
        case ZoneState::Empty:
            return "Empty";
        case ZoneState::ImplicitlyOpen:
            return "ImplicitlyOpen";
        case ZoneState::ExplicitlyOpen:
            return "ExplicitlyOpen";
        case ZoneState::Closed:
            return "Closed";
        case ZoneState::Full:
            return "Full";
        case ZoneState::ReadOnly:
            return "ReadOnly";
        case ZoneState::Offline:
            return "Offline";
    }
    return "Unknown";
}

bool isOpenZoneState(ZoneState state) noexcept {
    return state == ZoneState::ImplicitlyOpen ||
           state == ZoneState::ExplicitlyOpen;
}

bool isWritableZoneState(ZoneState state) noexcept {
    return state == ZoneState::ImplicitlyOpen ||
           state == ZoneState::ExplicitlyOpen;
}

bool canTransitionZone(ZoneState from, ZoneState to) noexcept {
    if (from == to) {
        return true;
    }
    if (to == ZoneState::ReadOnly || to == ZoneState::Offline) {
        return from != ZoneState::Offline;
    }

    switch (from) {
        case ZoneState::Empty:
            return to == ZoneState::ImplicitlyOpen ||
                   to == ZoneState::ExplicitlyOpen;
        case ZoneState::ImplicitlyOpen:
        case ZoneState::ExplicitlyOpen:
            return to == ZoneState::Closed || to == ZoneState::Full ||
                   to == ZoneState::Empty;
        case ZoneState::Closed:
            return to == ZoneState::ExplicitlyOpen ||
                   to == ZoneState::Full || to == ZoneState::Empty;
        case ZoneState::Full:
            return to == ZoneState::Empty;
        case ZoneState::ReadOnly:
            return to == ZoneState::Empty;
        case ZoneState::Offline:
            return false;
    }
    return false;
}

Zone::Zone(uint32_t zone_id, uint32_t blocks_per_zone)
    : id(zone_id), valid_bitmap(blocks_per_zone, 0U) {}

uint32_t Zone::validBlocks() const noexcept {
    uint32_t count = 0;
    for (uint8_t bit : valid_bitmap) {
        if (bit != 0U) {
            ++count;
        }
    }
    return count;
}

bool Zone::isOpen() const noexcept {
    return isOpenZoneState(state);
}

bool Zone::isActive() const noexcept {
    return state == ZoneState::ImplicitlyOpen ||
           state == ZoneState::ExplicitlyOpen ||
           state == ZoneState::Closed;
}

bool Zone::hasCapacityFor(uint32_t block_sectors,
                          uint32_t zone_capacity_sectors) const noexcept {
    return wp_sectors + static_cast<uint64_t>(block_sectors) <=
           static_cast<uint64_t>(zone_capacity_sectors);
}

}  // namespace zns
