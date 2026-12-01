#include "chunk_map.hpp"

#include "btrfs_format.hpp"
#include "codes.hpp"
#include "byte_codec.hpp"

#include <algorithm>

namespace btrfs_guard {

namespace {

using btrfs_guard::fmt::kBlockGroupDup;
using btrfs_guard::fmt::kBlockGroupRaid0;
using btrfs_guard::fmt::kBlockGroupRaid1;

bool logicalEndOf(const Chunk& chunk, std::uint64_t& end) {
    return !codec::addOverflowU64(chunk.logical_start, chunk.length, end);
}

bool sameDefinition(const Chunk& a, const Chunk& b) {
    if (a.logical_start != b.logical_start || a.length != b.length ||
        a.stripe_length != b.stripe_length || a.type_flags != b.type_flags ||
        a.num_stripes != b.num_stripes || a.sub_stripes != b.sub_stripes ||
        a.stripes.size() != b.stripes.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.stripes.size(); ++i) {
        if (a.stripes[i].devid != b.stripes[i].devid ||
            a.stripes[i].physical_offset != b.stripes[i].physical_offset) {
            return false;
        }
    }
    return true;
}

bool isMirrorProfile(const Chunk& chunk) {
    return (chunk.type_flags & (kBlockGroupDup | kBlockGroupRaid1)) != 0;
}

bool isRaid0Profile(const Chunk& chunk) {
    return (chunk.type_flags & kBlockGroupRaid0) != 0;
}

// Compute the exclusive physical end (absolute image offset) that stripe
// stripe_index can ever reach for logical addresses inside the chunk.
bool stripeReachableEnd(const Chunk& chunk, std::size_t stripe_index,
                        std::uint64_t& end) {
    const Stripe& stripe = chunk.stripes[stripe_index];

    if (isRaid0Profile(chunk) && chunk.num_stripes > 1 &&
        chunk.stripe_length != 0) {
        const std::uint64_t stripe_len = chunk.stripe_length;
        const std::uint64_t n = static_cast<std::uint64_t>(chunk.num_stripes);
        // Highest logical unit index touched by the chunk's logical range.
        const std::uint64_t max_unit = (chunk.length - 1) / stripe_len;
        const std::uint64_t si = static_cast<std::uint64_t>(stripe_index);
        if (si > max_unit) {
            end = stripe.physical_offset;
            return true;
        }
        // Largest unit k <= max_unit with k % n == si.
        const std::uint64_t q_max = (max_unit - si) / n;
        const std::uint64_t last_unit = si + n * q_max;
        const std::uint64_t units_on_stripe = last_unit / n + 1;
        std::uint64_t physical_extent = 0;
        if (__builtin_mul_overflow(units_on_stripe, stripe_len,
                                   &physical_extent)) {
            return false;
        }
        if (codec::addOverflowU64(stripe.physical_offset,
                                  physical_extent, end)) {
            return false;
        }
        return true;
    }

    // SINGLE and mirror profiles (DUP/RAID1/RAID1Cx) place a full copy of
    // the logical chunk on every stripe. For other geometries the chunk
    // length is a sound conservative upper bound on one stripe's extent.
    return !codec::addOverflowU64(stripe.physical_offset, chunk.length, end);
}

} // namespace

bool ChunkMap::insert(const Chunk& chunk, MapError& error) {
    if (chunk.num_stripes == 0 || chunk.stripes.empty() ||
        chunk.stripes.size() != static_cast<std::size_t>(chunk.num_stripes)) {
        error = {codes::kChunkNoStripes,
                 "chunk has no usable stripe array", chunk.logical_start};
        return false;
    }
    if (chunk.length == 0) {
        error = {codes::kChunkZeroLength,
                 "chunk logical length is zero", chunk.logical_start};
        return false;
    }
    if (isRaid0Profile(chunk) && chunk.stripe_length == 0) {
        error = {codes::kChunkMalformed,
                 "RAID0 chunk has zero stripe length", chunk.logical_start};
        return false;
    }

    std::uint64_t logical_end = 0;
    if (!logicalEndOf(chunk, logical_end)) {
        error = {codes::kChunkLogicalOverflow,
                 "logical_start + length overflows uint64",
                 chunk.logical_start};
        return false;
    }

    // Physical reachability bounds for every stripe.
    for (std::size_t i = 0; i < chunk.stripes.size(); ++i) {
        std::uint64_t physical_end = 0;
        if (!stripeReachableEnd(chunk, i, physical_end)) {
            error = {codes::kChunkPhysicalOob,
                     "stripe physical extent arithmetic overflow",
                     chunk.stripes[i].physical_offset};
            return false;
        }
        if (physical_end > image_size_) {
            error = {codes::kChunkPhysicalOob,
                     "stripe maps beyond image end (physical_end=" +
                         std::to_string(physical_end) +
                         ", image_size=" + std::to_string(image_size_) + ")",
                     chunk.stripes[i].physical_offset};
            return false;
        }
    }

    // Logical interval overlap / duplicate detection.
    for (const Chunk& existing : chunks_) {
        std::uint64_t existing_end = 0;
        if (!logicalEndOf(existing, existing_end)) {
            // Existing entries were validated; this is defensive only.
            error = {codes::kChunkLogicalOverflow,
                     "existing chunk logical end overflow",
                     existing.logical_start};
            return false;
        }
        const bool overlaps =
            chunk.logical_start < existing_end &&
            existing.logical_start < logical_end;
        if (!overlaps) {
            continue;
        }
        if (sameDefinition(chunk, existing)) {
            // Same chunk re-declared by sys_chunk_array and chunk tree.
            return true;
        }
        error = {codes::kChunkLogicalOverlap,
                 "logical chunk interval [" +
                     std::to_string(chunk.logical_start) + "," +
                     std::to_string(logical_end) +
                     ") overlaps existing chunk [" +
                     std::to_string(existing.logical_start) + "," +
                     std::to_string(existing_end) + ")",
                 chunk.logical_start};
        return false;
    }

    chunks_.push_back(chunk);
    return true;
}

TranslateStatus ChunkMap::translate(std::uint64_t logical,
                                     std::uint64_t& physical) const {
    for (const Chunk& chunk : chunks_) {
        std::uint64_t end = 0;
        if (!logicalEndOf(chunk, end) || logical < chunk.logical_start ||
            logical >= end) {
            continue;
        }
        const std::uint64_t relative = logical - chunk.logical_start;

        if (chunk.num_stripes == 1 || isMirrorProfile(chunk)) {
            const Stripe& primary = chunk.stripes.front();
            std::uint64_t mapped = 0;
            if (codec::addOverflowU64(primary.physical_offset, relative,
                                      mapped)) {
                return TranslateStatus::UnsupportedGeometry;
            }
            physical = mapped;
            return TranslateStatus::Ok;
        }

        if (isRaid0Profile(chunk) && chunk.stripe_length != 0) {
            const std::uint64_t stripe_len = chunk.stripe_length;
            const std::uint64_t n =
                static_cast<std::uint64_t>(chunk.num_stripes);
            const std::uint64_t stripe_unit = relative / stripe_len;
            const std::uint64_t stripe_offset = relative % stripe_len;
            const std::uint64_t stripe_index = stripe_unit % n;
            const std::uint64_t unit_group = stripe_unit / n;
            if (stripe_index >= chunk.stripes.size()) {
                return TranslateStatus::UnsupportedGeometry;
            }
            const Stripe& stripe = chunk.stripes[static_cast<std::size_t>(
                stripe_index)];
            std::uint64_t mapped = 0;
            std::uint64_t group_offset = 0;
            if (__builtin_mul_overflow(unit_group, stripe_len,
                                       &group_offset) ||
                codec::addOverflowU64(stripe.physical_offset, group_offset,
                                      mapped) ||
                codec::addOverflowU64(mapped, stripe_offset, mapped)) {
                return TranslateStatus::UnsupportedGeometry;
            }
            physical = mapped;
            return TranslateStatus::Ok;
        }

        return TranslateStatus::UnsupportedGeometry;
    }
    return TranslateStatus::NotMapped;
}

} // namespace btrfs_guard
