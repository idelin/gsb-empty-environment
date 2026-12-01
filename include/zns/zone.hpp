#pragma once

#include "zns/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace zns {

enum class ZoneState : uint8_t {
    Empty = 0,
    ImplicitlyOpen = 1,
    ExplicitlyOpen = 2,
    Closed = 3,
    Full = 4,
    ReadOnly = 5,
    Offline = 6
};

enum class ZoneOpenMode : uint8_t {
    Explicit = 0,
    Implicit = 1
};

const char* zoneStateName(ZoneState state) noexcept;
bool isOpenZoneState(ZoneState state) noexcept;
bool isWritableZoneState(ZoneState state) noexcept;
bool canTransitionZone(ZoneState from, ZoneState to) noexcept;

struct Zone {
    uint32_t id = 0;
    ZoneState state = ZoneState::Empty;
    uint64_t wp_sectors = 0;
    uint32_t in_flight_writes = 0;
    uint64_t write_count = 0;
    uint64_t reset_count = 0;
    std::vector<uint8_t> valid_bitmap;

    Zone() = default;
    Zone(uint32_t zone_id, uint32_t blocks_per_zone);

    uint32_t validBlocks() const noexcept;
    bool isOpen() const noexcept;
    bool isActive() const noexcept;
    bool hasCapacityFor(uint32_t block_sectors,
                        uint32_t zone_capacity_sectors) const noexcept;
};

struct ZoneInfo {
    uint32_t id = 0;
    ZoneState state = ZoneState::Empty;
    uint64_t wp_sectors = 0;
    uint64_t capacity_sectors = 0;
    uint32_t valid_blocks = 0;
    uint32_t blocks_per_zone = 0;
    uint32_t in_flight_writes = 0;
    uint64_t write_count = 0;
    uint64_t reset_count = 0;
    std::vector<uint8_t> valid_bitmap;
};

}  // namespace zns
