// SPDX-License-Identifier: MIT
//
// Ordered, non-overlapping IOVA interval tree for one address-space domain.
//
// The tree is backed by std::map keyed by Mapping::virt_start.  Because
// insertions are rejected whenever they overlap an existing interval, the
// map stays disjoint and ordered; predecessor/successor lookups give
// logarithmic overlap and containment queries.  This is the standard
// "interval tree" kernel used by virtio-iommu VMM implementations
// (QEMU's interval_tree and crosvm's interval map play the same role).

#ifndef VIRTIO_IOMMU_INTERVAL_TREE_HPP
#define VIRTIO_IOMMU_INTERVAL_TREE_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "virtio_iommu/types.hpp"

namespace virtio_iommu {

class IntervalTree {
public:
    using IntervalMap = std::map<std::uint64_t, Mapping>;
    using const_iterator = IntervalMap::const_iterator;

    IntervalTree() = default;
    IntervalTree(const IntervalTree&) = default;
    IntervalTree& operator=(const IntervalTree&) = default;
    IntervalTree(IntervalTree&&) noexcept = default;
    IntervalTree& operator=(IntervalTree&&) noexcept = default;

    // Insert an interval.  Returns false (without modifying the tree) when
    // the interval is malformed or overlaps any existing interval, including
    // a zero-length adjacency ambiguity at shared endpoints: ranges are
    // inclusive, so [0, 4095] and [4096, 8191] are disjoint while
    // [0, 4096] and [4096, 8191] overlap at address 4096.
    bool insert(const Mapping& mapping) {
        if (mapping.virt_start > mapping.virt_end) {
            return false;
        }
        if (first_overlap(mapping.virt_start, mapping.virt_end) != nullptr) {
            return false;
        }
        intervals_.emplace(mapping.virt_start, mapping);
        return true;
    }

    bool erase(std::uint64_t virt_start) {
        return intervals_.erase(virt_start) != 0;
    }

    void clear() noexcept {
        intervals_.clear();
    }

    std::size_t size() const noexcept {
        return intervals_.size();
    }

    bool empty() const noexcept {
        return intervals_.empty();
    }

    const IntervalMap& intervals() const noexcept {
        return intervals_;
    }

    const_iterator begin() const noexcept { return intervals_.begin(); }
    const_iterator end() const noexcept { return intervals_.end(); }

    // Return the mapping containing `address`, or nullptr.
    const Mapping* find_containing(std::uint64_t address) const {
        auto it = intervals_.upper_bound(address);
        if (it == intervals_.begin()) {
            return nullptr;
        }
        --it;
        return it->second.contains(address) ? &it->second : nullptr;
    }

    // Return any interval intersecting the inclusive range [start, end].
    const Mapping* first_overlap(std::uint64_t start, std::uint64_t end) const {
        if (start > end || intervals_.empty()) {
            return nullptr;
        }

        // Largest interval with virt_start <= start: it may extend into the
        // query range from the left.
        auto predecessor = intervals_.upper_bound(start);
        if (predecessor != intervals_.begin()) {
            --predecessor;
            if (predecessor->second.virt_end >= start) {
                return &predecessor->second;
            }
        }

        // Remaining candidates start inside (start, end].
        auto it = intervals_.upper_bound(start);
        while (it != intervals_.end() && it->first <= end) {
            return &it->second;
        }
        return nullptr;
    }

    // All intervals intersecting [start, end], ordered by virt_start.
    std::vector<Mapping> overlaps(std::uint64_t start, std::uint64_t end) const {
        std::vector<Mapping> result;
        if (start > end || intervals_.empty()) {
            return result;
        }

        auto predecessor = intervals_.upper_bound(start);
        if (predecessor != intervals_.begin()) {
            --predecessor;
            if (predecessor->second.virt_end >= start) {
                result.push_back(predecessor->second);
            }
        }

        auto it = intervals_.upper_bound(start);
        while (it != intervals_.end() && it->first <= end) {
            result.push_back(it->second);
            ++it;
        }
        return result;
    }

    enum class UnmapOutcome {
        Removed,     // all touched segments were fully covered and erased
        NoMatch,     // the request range touches no mapping
        Partial,     // a touched segment is only partially covered; nothing erased
    };

    // Spec-conformant whole-segment unmap.
    //
    // Every existing mapping intersected by [start, end] must be completely
    // contained in the request range.  If the request cuts through the
    // middle or an edge of any mapping, the whole operation is rejected and
    // the tree is left untouched so that no fragment islands are created.
    UnmapOutcome unmap_whole(std::uint64_t start, std::uint64_t end,
                             std::size_t* removed_count = nullptr) {
        std::vector<Mapping> touched = overlaps(start, end);
        if (touched.empty()) {
            if (removed_count != nullptr) {
                *removed_count = 0;
            }
            return UnmapOutcome::NoMatch;
        }

        for (const Mapping& mapping : touched) {
            if (mapping.virt_start < start || mapping.virt_end > end) {
                if (removed_count != nullptr) {
                    *removed_count = 0;
                }
                return UnmapOutcome::Partial;
            }
        }

        for (const Mapping& mapping : touched) {
            intervals_.erase(mapping.virt_start);
        }
        if (removed_count != nullptr) {
            *removed_count = touched.size();
        }
        return UnmapOutcome::Removed;
    }

private:
    IntervalMap intervals_;
};

}  // namespace virtio_iommu

#endif  // VIRTIO_IOMMU_INTERVAL_TREE_HPP
