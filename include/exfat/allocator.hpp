#pragma once

#include <cstdint>
#include <vector>

#include "exfat/bitmap.hpp"
#include "exfat/fat.hpp"

namespace exfat {

class ClusterAllocator {
public:
    struct Allocation {
        std::uint32_t first_cluster = 0u;
        std::uint32_t cluster_count = 0u;
        bool no_fat_chain = true;
    };

    struct GrowInfo {
        std::uint32_t previous_cluster_count = 0u;
        std::uint32_t added_clusters = 0u;
        bool transitioned_to_fat_chain = false;
    };

    ClusterAllocator(AllocationBitmap& bitmap, FatTable& fat);

    // A new contiguous allocation only sets bitmap bits. FAT entries are left
    // untouched while NoFatChain remains 1.
    Result<Allocation> create(std::uint32_t cluster_count,
                              std::uint32_t hint = kFirstCluster);

    // Grows an allocation. If an adjacent extension is impossible and the
    // file currently has NoFatChain=1, the complete historical chain is
    // written to FAT first and only then is Allocation::no_fat_chain cleared.
    Error grow(Allocation& allocation,
               std::uint32_t target_cluster_count,
               GrowInfo* info = nullptr,
               std::uint32_t hint = 0u);

    Error release(const Allocation& allocation);

    Result<std::vector<std::uint32_t>> materialize(
        const Allocation& allocation) const;
    Error validate(const Allocation& allocation) const;

private:
    Error allocate_any(std::uint32_t count,
                       std::uint32_t hint,
                       std::vector<std::uint32_t>* clusters);
    void rollback(const std::vector<std::uint32_t>& clusters);

    AllocationBitmap& bitmap_;
    FatTable& fat_;
};

} // namespace exfat
