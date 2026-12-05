#include "exfat/allocator.hpp"

namespace exfat {

ClusterAllocator::ClusterAllocator(AllocationBitmap& bitmap, FatTable& fat)
    : bitmap_(bitmap), fat_(fat) {}

Error ClusterAllocator::allocate_any(std::uint32_t count,
                                     std::uint32_t hint,
                                     std::vector<std::uint32_t>* clusters) {
    if (clusters == nullptr || count == 0u) {
        return Error::InvalidArgument;
    }
    clusters->clear();

    Result<ClusterRun> run = bitmap_.find_free_run(count, hint);
    if (run) {
        const ClusterRun found = run.value();
        const Error error = bitmap_.allocate_at(found.first, found.count);
        if (error != Error::None) {
            return error;
        }
        clusters->reserve(found.count);
        for (std::uint32_t i = 0u; i < found.count; ++i) {
            clusters->push_back(found.first + i);
        }
        return Error::None;
    }

    std::uint32_t cursor = hint;
    if (cursor < kFirstCluster || cursor > bitmap_.last_cluster()) {
        cursor = kFirstCluster;
    }
    clusters->reserve(count);
    for (std::uint32_t i = 0u; i < count; ++i) {
        Result<ClusterRun> single = bitmap_.find_free_run(1u, cursor);
        if (!single) {
            rollback(*clusters);
            clusters->clear();
            return single.error();
        }
        const ClusterRun found = single.value();
        const Error error = bitmap_.allocate_at(found.first, 1u);
        if (error != Error::None) {
            rollback(*clusters);
            clusters->clear();
            return error;
        }
        clusters->push_back(found.first);
        if (found.first == bitmap_.last_cluster()) {
            cursor = kFirstCluster;
        } else {
            cursor = found.first + 1u;
        }
    }
    return Error::None;
}

void ClusterAllocator::rollback(const std::vector<std::uint32_t>& clusters) {
    for (const std::uint32_t cluster : clusters) {
        (void)bitmap_.free_at(cluster, 1u);
    }
}

Result<ClusterAllocator::Allocation> ClusterAllocator::create(
    std::uint32_t cluster_count,
    std::uint32_t hint) {
    Allocation allocation;
    if (cluster_count == 0u) {
        return allocation;
    }
    if (cluster_count > bitmap_.cluster_count()) {
        return Error::OutOfSpace;
    }
    std::vector<std::uint32_t> clusters;
    const Error alloc_error =
        allocate_any(cluster_count, hint, &clusters);
    if (alloc_error != Error::None) {
        return alloc_error;
    }

    bool contiguous = true;
    for (std::size_t i = 0; i < clusters.size(); ++i) {
        if (clusters[i] !=
            static_cast<std::uint32_t>(clusters[0] + static_cast<std::uint32_t>(i))) {
            contiguous = false;
            break;
        }
    }
    if (!contiguous) {
        const Error chain_error = fat_.write_chain(clusters);
        if (chain_error != Error::None) {
            rollback(clusters);
            return chain_error;
        }
    }
    allocation.first_cluster = clusters.front();
    allocation.cluster_count = cluster_count;
    allocation.no_fat_chain = contiguous;
    return allocation;
}

Error ClusterAllocator::grow(Allocation& allocation,
                             std::uint32_t target_cluster_count,
                             GrowInfo* info,
                             std::uint32_t hint) {
    if (target_cluster_count < allocation.cluster_count) {
        return Error::Unsupported;
    }
    if (target_cluster_count == allocation.cluster_count) {
        return Error::None;
    }
    if (target_cluster_count > bitmap_.cluster_count()) {
        return Error::OutOfSpace;
    }

    if (allocation.cluster_count == 0u) {
        Result<Allocation> created = create(target_cluster_count, hint);
        if (!created) {
            return created.error();
        }
        if (info != nullptr) {
            info->previous_cluster_count = 0u;
            info->added_clusters = target_cluster_count;
            info->transitioned_to_fat_chain = !created.value().no_fat_chain;
        }
        allocation = created.value();
        return Error::None;
    }

    Result<std::vector<std::uint32_t>> old_result =
        materialize(allocation);
    if (!old_result) {
        return old_result.error();
    }
    const std::vector<std::uint32_t> old_clusters = old_result.take();
    const std::uint32_t delta =
        target_cluster_count - allocation.cluster_count;
    const std::uint32_t last = old_clusters.back();
    std::uint32_t extension_hint = hint;
    if (extension_hint == 0u) {
        if (last == 0xFFFFFFFFu) {
            extension_hint = kFirstCluster;
        } else {
            extension_hint = last + 1u;
        }
    }

    std::vector<std::uint32_t> new_clusters;
    bool adjacent = false;
    if (last != 0xFFFFFFFFu &&
        bitmap_.is_range_free(last + 1u, delta)) {
        const Error allocate_error =
            bitmap_.allocate_at(last + 1u, delta);
        if (allocate_error != Error::None) {
            return allocate_error;
        }
        adjacent = true;
        new_clusters.reserve(delta);
        for (std::uint32_t i = 0u; i < delta; ++i) {
            new_clusters.push_back(last + 1u + i);
        }
    }
    if (!adjacent) {
        const Error alloc_error =
            allocate_any(delta, extension_hint, &new_clusters);
        if (alloc_error != Error::None) {
            return alloc_error;
        }
    }

    const bool stay_unlinked = allocation.no_fat_chain && adjacent;
    if (!stay_unlinked) {
        std::vector<std::uint32_t> combined;
        combined.reserve(old_clusters.size() + new_clusters.size());
        combined.insert(combined.end(), old_clusters.begin(), old_clusters.end());
        combined.insert(combined.end(), new_clusters.begin(), new_clusters.end());
        const Error chain_error = fat_.write_chain(combined);
        if (chain_error != Error::None) {
            rollback(new_clusters);
            return chain_error;
        }
    }

    const bool was_unlinked = allocation.no_fat_chain;
    allocation.cluster_count = target_cluster_count;
    allocation.no_fat_chain = stay_unlinked;
    if (info != nullptr) {
        info->previous_cluster_count =
            allocation.cluster_count - delta;
        info->added_clusters = delta;
        info->transitioned_to_fat_chain =
            was_unlinked && !allocation.no_fat_chain;
    }
    return Error::None;
}

Result<std::vector<std::uint32_t>> ClusterAllocator::materialize(
    const Allocation& allocation) const {
    std::vector<std::uint32_t> clusters;
    if (allocation.cluster_count == 0u) {
        if (allocation.first_cluster != 0u) {
            return Error::InvalidArgument;
        }
        return clusters;
    }
    if (allocation.first_cluster < kFirstCluster) {
        return Error::InvalidArgument;
    }

    if (allocation.no_fat_chain) {
        const std::uint64_t end =
            static_cast<std::uint64_t>(allocation.first_cluster) +
            static_cast<std::uint64_t>(allocation.cluster_count) - 1u;
        if (end > static_cast<std::uint64_t>(bitmap_.last_cluster())) {
            return Error::OutOfRange;
        }
        clusters.reserve(allocation.cluster_count);
        for (std::uint32_t i = 0u; i < allocation.cluster_count; ++i) {
            const std::uint32_t cluster = allocation.first_cluster + i;
            if (!bitmap_.is_allocated(cluster)) {
                return Error::BitmapCorrupt;
            }
            clusters.push_back(cluster);
        }
        return clusters;
    }

    Result<ChainWalk> walked =
        fat_.walk(allocation.first_cluster, allocation.cluster_count);
    if (!walked) {
        return walked.error();
    }
    if (!walked.value().reached_eof ||
        walked.value().clusters.size() !=
            static_cast<std::size_t>(allocation.cluster_count)) {
        return Error::ChainLengthMismatch;
    }
    for (const std::uint32_t cluster : walked.value().clusters) {
        if (!bitmap_.is_allocated(cluster)) {
            return Error::BitmapCorrupt;
        }
    }
    return std::move(walked.value().clusters);
}

Error ClusterAllocator::validate(const Allocation& allocation) const {
    Result<std::vector<std::uint32_t>> result = materialize(allocation);
    return result.ok() ? Error::None : result.error();
}

Error ClusterAllocator::release(const Allocation& allocation) {
    if (allocation.cluster_count == 0u) {
        return allocation.first_cluster == 0u ? Error::None
                                              : Error::InvalidArgument;
    }
    Result<std::vector<std::uint32_t>> materialized =
        materialize(allocation);
    if (!materialized) {
        return materialized.error();
    }
    const std::vector<std::uint32_t> clusters = materialized.take();

    Error error = Error::None;
    if (allocation.no_fat_chain) {
        error = bitmap_.free_at(allocation.first_cluster,
                                allocation.cluster_count);
    } else {
        for (const std::uint32_t cluster : clusters) {
            const Error free_error = bitmap_.free_at(cluster, 1u);
            if (free_error != Error::None) {
                error = free_error;
                break;
            }
        }
        if (error == Error::None) {
            error = fat_.clear_chain(clusters);
        }
    }
    return error;
}

} // namespace exfat
