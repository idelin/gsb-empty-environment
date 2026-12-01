#pragma once

#include "zns/types.hpp"

#include <cstdint>

namespace zns {

struct Geometry {
    uint32_t sector_size = 512;
    uint32_t block_size = 512;
    uint32_t zone_count = 4;
    uint32_t zone_capacity_sectors = 64;
    uint32_t max_open_zones = 2;
    uint32_t max_active_zones = 2;
    uint32_t metadata_segment_sectors = 4096;

    void validate() const;

    uint32_t block_sectors() const {
        return block_size / sector_size;
    }

    uint32_t blocks_per_zone() const {
        return zone_capacity_sectors / block_sectors();
    }

    uint64_t data_sector_count() const {
        return static_cast<uint64_t>(zone_count) * zone_capacity_sectors;
    }

    uint64_t metadata_sector_count() const {
        return static_cast<uint64_t>(kSuperblockSlotCount) +
               metadata_segment_sectors;
    }

    static constexpr uint32_t kSuperblockSlotCount = 2;
    static constexpr uint32_t kSuperblockStartLba = 0;
    static constexpr uint32_t kSegmentStartLba = kSuperblockSlotCount;
};

bool operator==(const Geometry& lhs, const Geometry& rhs) noexcept;

}  // namespace zns
