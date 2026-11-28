#include "tzc400/permission.hpp"

#include <algorithm>
#include <set>
#include <sstream>

namespace tzc400 {
namespace {

using u128 = __uint128_t;

const RegionModel &region0(const TzcModel &model) { return model.regions[0]; }

uint16_t hit_mask_at(const TzcModel &model, uint64_t address,
                     uint32_t filter) {
    uint16_t mask = 0u;
    for (uint32_t index = 1; index < kRegionCount; ++index) {
        const RegionModel &region = model.regions[index];
        if (region.active_on_filter(filter) && region.contains(address)) {
            mask |= static_cast<uint16_t>(uint16_t{1u} << index);
        }
    }
    return mask;
}

bool permission_bit(const RegionModel &region, SecurityState security,
                    AccessKind access, uint32_t nsaid) {
    if (security == SecurityState::Secure) {
        return access == AccessKind::Read ? region.secure_read_enable
                                          : region.secure_write_enable;
    }
    const uint16_t matrix = access == AccessKind::Read
                                ? region.nsaid_read_enable
                                : region.nsaid_write_enable;
    return (matrix & (uint16_t{1u} << nsaid)) != 0u;
}

} // namespace

PermissionTable PermissionTable::build(const TzcModel &model,
                                       Report &report) {
    PermissionTable table(model);

    // Collect every boundary at which the region-hit state can change.
    // Boundaries are half-open starts; the final boundary closes the space.
    std::set<u128> boundaries;
    boundaries.insert(0u);
    boundaries.insert(static_cast<u128>(model.space_top()) + 1u);

    for (uint32_t index = 1; index < kRegionCount; ++index) {
        const RegionModel &region = model.regions[index];
        if (!region.enabled) {
            continue;
        }
        boundaries.insert(region.base);
        boundaries.insert(static_cast<u128>(region.top) + 1u);
        if (region.subregion_disable_mask != 0u) {
            const u128 size =
                static_cast<u128>(region.top) - region.base + 1u;
            const u128 subregion_size = size / kSubregionCount;
            for (uint32_t sub = 1; sub < kSubregionCount; ++sub) {
                boundaries.insert(static_cast<u128>(region.base) +
                                  subregion_size * sub);
            }
        }
    }

    std::vector<u128> sorted(boundaries.begin(), boundaries.end());
    table.segments_.reserve(sorted.size() - 1u);

    for (std::size_t i = 0; i + 1u < sorted.size(); ++i) {
        Segment segment;
        segment.start = static_cast<uint64_t>(sorted[i]);
        segment.end = static_cast<uint64_t>(sorted[i + 1u] - 1u);
        const uint64_t probe = segment.start;
        for (uint32_t filter = 0; filter < model.filter_count; ++filter) {
            segment.hit_masks[filter] = hit_mask_at(model, probe, filter);
            if (segment.hit_masks[filter] != 0u &&
                (segment.hit_masks[filter] &
                 (segment.hit_masks[filter] - 1u)) != 0u) {
                table.has_conflict_ = true;
            }
        }
        table.segments_.push_back(segment);
    }

    // Report every distinct colliding region pair and its address range.
    for (const Segment &segment : table.segments_) {
        for (uint32_t filter = 0; filter < model.filter_count; ++filter) {
            const uint16_t mask = segment.hit_masks[filter];
            if (mask == 0u || (mask & (mask - 1u)) == 0u) {
                continue;
            }
            for (uint32_t a = 1; a < kRegionCount; ++a) {
                for (uint32_t b = a + 1u; b < kRegionCount; ++b) {
                    if ((mask & (uint16_t{1u} << a)) != 0u &&
                        (mask & (uint16_t{1u} << b)) != 0u) {
                        std::ostringstream message;
                        message << "regions " << a << " and " << b
                                << " both actively cover [0x" << std::hex
                                << segment.start << ", 0x" << segment.end
                                << std::dec << "] on filter " << filter
                                << "; TZC-400 overlap priority is undefined";
                        report.error("REGION_OVERLAP_CONFLICT",
                                     message.str());
                    }
                }
            }
        }
    }

    return table;
}

const Segment &PermissionTable::segment_at(uint64_t address) const {
    auto it = std::upper_bound(
        segments_.begin(), segments_.end(), address,
        [](uint64_t value, const Segment &segment) {
            return value < segment.start;
        });
    // upper_bound gives the first segment starting after address.
    return *(--it);
}

Decision PermissionTable::decide(uint64_t address, uint32_t filter,
                                 SecurityState security, AccessKind access,
                                 uint32_t nsaid) const {
    if (filter >= model_.filter_count || nsaid >= kNsaidCount ||
        address > model_.space_top()) {
        return Decision::Deny;
    }

    // A closed gate keeper fails closed: the filter path rejects all traffic.
    const bool gate_open = access == AccessKind::Read
                               ? model_.gate_read_open(filter)
                               : model_.gate_write_open(filter);
    if (!gate_open) {
        return Decision::Deny;
    }

    const Segment &segment = segment_at(address);
    const uint16_t mask = segment.hit_masks[filter];

    if (mask != 0u && (mask & (mask - 1u)) != 0u) {
        return Decision::Conflict;
    }

    const RegionModel *effective = &region0(model_);
    if (mask != 0u) {
        const uint32_t index =
            static_cast<uint32_t>(__builtin_ctz(mask));
        effective = &model_.regions[index];
    }

    return permission_bit(*effective, security, access, nsaid)
               ? Decision::Allow
               : Decision::Deny;
}

} // namespace tzc400
