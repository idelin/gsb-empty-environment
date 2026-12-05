#include "exfat/fat.hpp"

#include <unordered_map>
#include <unordered_set>

namespace exfat {

FatTable::FatTable(std::uint32_t cluster_count)
    : cluster_count_(cluster_count),
      entries_(static_cast<std::size_t>(cluster_count) + 2u, kFatFree) {}

bool FatTable::valid_cluster(std::uint32_t cluster) const noexcept {
    return cluster >= kFirstCluster &&
           static_cast<std::uint64_t>(cluster) <=
               static_cast<std::uint64_t>(cluster_count_) +
                   static_cast<std::uint64_t>(kFirstCluster) - 1u;
}

bool FatTable::valid_value(std::uint32_t value,
                           std::uint32_t cluster_count) noexcept {
    if (value == kFatFree || value == kFatBad || is_fat_eof(value)) {
        return true;
    }
    return value >= kFirstCluster &&
           static_cast<std::uint64_t>(value) <=
               static_cast<std::uint64_t>(cluster_count) +
                   static_cast<std::uint64_t>(kFirstCluster) - 1u;
}

std::uint32_t FatTable::get(std::uint32_t cluster) const noexcept {
    if (!valid_cluster(cluster)) {
        return kFatBad;
    }
    return entries_[static_cast<std::size_t>(cluster)];
}

bool FatTable::is_free(std::uint32_t cluster) const noexcept {
    return valid_cluster(cluster) && get(cluster) == kFatFree;
}

Error FatTable::set_entry(std::uint32_t cluster, std::uint32_t value) {
    if (!valid_cluster(cluster) || !valid_value(value, cluster_count_)) {
        return Error::FatCorrupt;
    }
    entries_[static_cast<std::size_t>(cluster)] = value;
    return Error::None;
}

Error FatTable::apply_updates_atomic(const std::vector<FatUpdate>& updates) {
    std::unordered_map<std::uint32_t, std::uint32_t> pending;
    pending.reserve(updates.size());
    for (const FatUpdate& update : updates) {
        if (!valid_cluster(update.cluster) ||
            !valid_value(update.value, cluster_count_)) {
            return Error::FatCorrupt;
        }
        const auto existing = pending.find(update.cluster);
        if (existing != pending.end() && existing->second != update.value) {
            return Error::InvalidArgument;
        }
        pending[update.cluster] = update.value;
    }
    for (const auto& item : pending) {
        entries_[static_cast<std::size_t>(item.first)] = item.second;
    }
    return Error::None;
}

Error FatTable::write_chain(const std::vector<std::uint32_t>& clusters) {
    if (clusters.empty()) {
        return Error::None;
    }
    std::unordered_set<std::uint32_t> seen;
    seen.reserve(clusters.size());
    std::vector<FatUpdate> updates;
    updates.reserve(clusters.size());
    for (std::size_t i = 0; i < clusters.size(); ++i) {
        const std::uint32_t cluster = clusters[i];
        if (!valid_cluster(cluster)) {
            return Error::FatCorrupt;
        }
        if (!seen.insert(cluster).second) {
            return Error::ChainCycle;
        }
        std::uint32_t next = kFatEof;
        if ((i + 1u) < clusters.size()) {
            next = clusters[i + 1u];
        }
        updates.push_back(FatUpdate{cluster, next});
    }
    return apply_updates_atomic(updates);
}

Error FatTable::clear_chain(const std::vector<std::uint32_t>& clusters) {
    std::vector<FatUpdate> updates;
    updates.reserve(clusters.size());
    for (const std::uint32_t cluster : clusters) {
        if (!valid_cluster(cluster)) {
            return Error::FatCorrupt;
        }
        updates.push_back(FatUpdate{cluster, kFatFree});
    }
    return apply_updates_atomic(updates);
}

Result<ChainWalk> FatTable::walk(std::uint32_t first,
                                 std::uint32_t expected_count) const {
    ChainWalk result;
    if (first == 0u) {
        if (expected_count == 0u) {
            result.reached_eof = true;
            return result;
        }
        return Error::ChainLengthMismatch;
    }
    if (!valid_cluster(first)) {
        return Error::FatCorrupt;
    }
    if (expected_count > cluster_count_) {
        return Error::ChainLengthMismatch;
    }

    const bool exact = expected_count != 0u;
    const std::size_t exact_size = static_cast<std::size_t>(expected_count);
    std::unordered_set<std::uint32_t> seen;
    seen.reserve(exact ? exact_size : static_cast<std::size_t>(cluster_count_));

    std::uint32_t current = first;
    for (std::size_t step = 0; step <= static_cast<std::size_t>(cluster_count_);
         ++step) {
        if (!valid_cluster(current)) {
            return Error::FatCorrupt;
        }
        if (!seen.insert(current).second) {
            return Error::ChainCycle;
        }
        result.clusters.push_back(current);

        const std::uint32_t next = get(current);
        if (is_fat_eof(next)) {
            if (exact && result.clusters.size() != exact_size) {
                return Error::ChainLengthMismatch;
            }
            result.reached_eof = true;
            return result;
        }
        if (next == kFatFree || next == kFatBad || !valid_cluster(next)) {
            return Error::FatCorrupt;
        }
        if (exact && result.clusters.size() == exact_size) {
            if (seen.find(next) != seen.end()) {
                return Error::ChainCycle;
            }
            return Error::ChainLengthMismatch;
        }
        current = next;
    }
    return Error::ChainCycle;
}

Result<FatTable> FatTable::from_bytes(
    std::uint32_t cluster_count,
    const std::vector<std::uint8_t>& bytes) {
    FatTable table(cluster_count);
    const std::size_t required = table.entries_.size() * 4u;
    if (bytes.size() < required) {
        return Error::InvalidArgument;
    }
    for (std::size_t i = 0; i < table.entries_.size(); ++i) {
        const std::uint32_t value = read_le32(&bytes[i * 4u]);
        if (i >= 2u && !valid_value(value, cluster_count)) {
            return Error::FatCorrupt;
        }
        table.entries_[i] = value;
    }
    return table;
}

std::vector<std::uint8_t> FatTable::to_bytes() const {
    std::vector<std::uint8_t> bytes(entries_.size() * 4u, 0u);
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        write_le32(&bytes[i * 4u], entries_[i]);
    }
    return bytes;
}

} // namespace exfat
