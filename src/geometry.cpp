#include "zns/geometry.hpp"

namespace zns {

void Geometry::validate() const {
    if (sector_size == 0U || (sector_size % 512U) != 0U) {
        throwError(ErrorCode::InvalidArgument,
                   "sector_size must be a positive multiple of 512");
    }
    if (block_size == 0U || (block_size % sector_size) != 0U) {
        throwError(ErrorCode::InvalidArgument,
                   "block_size must be a multiple of sector_size");
    }
    if (zone_count == 0U) {
        throwError(ErrorCode::InvalidArgument, "zone_count must be positive");
    }
    if (zone_capacity_sectors == 0U ||
        (zone_capacity_sectors % block_sectors()) != 0U) {
        throwError(ErrorCode::InvalidArgument,
                   "zone_capacity_sectors must be a multiple of block sectors");
    }
    if (max_open_zones == 0U || max_open_zones > zone_count) {
        throwError(ErrorCode::InvalidArgument,
                   "max_open_zones must be in [1, zone_count]");
    }
    if (max_active_zones == 0U || max_active_zones < max_open_zones ||
        max_active_zones > zone_count) {
        throwError(ErrorCode::InvalidArgument,
                   "max_active_zones must be in [max_open_zones, zone_count]");
    }
    if (metadata_segment_sectors == 0U) {
        throwError(ErrorCode::InvalidArgument,
                   "metadata_segment_sectors must be positive");
    }
}

bool operator==(const Geometry& lhs, const Geometry& rhs) noexcept {
    return lhs.sector_size == rhs.sector_size &&
           lhs.block_size == rhs.block_size &&
           lhs.zone_count == rhs.zone_count &&
           lhs.zone_capacity_sectors == rhs.zone_capacity_sectors &&
           lhs.max_open_zones == rhs.max_open_zones &&
           lhs.max_active_zones == rhs.max_active_zones &&
           lhs.metadata_segment_sectors == rhs.metadata_segment_sectors;
}

}  // namespace zns
