#ifndef SMMUV3_TLB_HPP
#define SMMUV3_TLB_HPP

#include "smmuv3/types.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace smmuv3 {

struct TlbKey {
    std::uint32_t stream_id{0};
    std::uint16_t vmid{0};
    std::uint16_t asid{0};
    std::uint64_t va{0};

    [[nodiscard]] bool operator==(const TlbKey& other) const noexcept {
        return stream_id == other.stream_id && vmid == other.vmid &&
               asid == other.asid && va == other.va;
    }
};

struct TlbKeyHash {
    [[nodiscard]] std::size_t operator()(const TlbKey& key) const noexcept {
        std::uint64_t hash = key.va;
        hash ^= static_cast<std::uint64_t>(key.stream_id) + 0x9E3779B97F4A7C15ULL +
                (hash << 6U) + (hash >> 2U);
        hash ^= static_cast<std::uint64_t>(key.vmid) + 0xBF58476D1CE4E5B9ULL +
                (hash << 6U) + (hash >> 2U);
        hash ^= static_cast<std::uint64_t>(key.asid) + 0x94D049BB133111EBULL +
                (hash << 6U) + (hash >> 2U);
        return static_cast<std::size_t>(hash ^ (hash >> 32U));
    }
};

struct TlbEntry {
    std::uint64_t pa{0};
    std::uint64_t ipa{0};
    Permissions stage1{};
    Permissions stage2{};
    Permissions effective{};
    bool stage2_used{false};
};

struct TlbStats {
    std::uint64_t lookups{0};
    std::uint64_t hits{0};
    std::uint64_t misses{0};
    std::uint64_t inserts{0};
    std::uint64_t invalidations{0};
};

class Tlb {
public:
    [[nodiscard]] bool lookup(const TlbKey& key, TlbEntry& out) {
        ++stats_.lookups;
        const auto it = entries_.find(key);
        if (it == entries_.end()) {
            ++stats_.misses;
            return false;
        }
        ++stats_.hits;
        out = it->second;
        return true;
    }

    void insert(const TlbKey& key, const TlbEntry& entry) {
        entries_[key] = entry;
        ++stats_.inserts;
    }

    [[nodiscard]] bool contains(const TlbKey& key) const {
        return entries_.find(key) != entries_.end();
    }

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

    void clear() noexcept {
        entries_.clear();
        stats_ = TlbStats{};
    }

    [[nodiscard]] const TlbStats& stats() const noexcept { return stats_; }
    void reset_stats() noexcept { stats_ = TlbStats{}; }

    std::size_t invalidate_ste(std::uint32_t stream_id) {
        return erase_if([stream_id](const TlbKey& key) {
            return key.stream_id == stream_id;
        });
    }

    std::size_t invalidate_cd(std::uint32_t stream_id) {
        return erase_if([stream_id](const TlbKey& key) {
            return key.stream_id == stream_id;
        });
    }

    std::size_t invalidate_nh_asid(std::uint16_t vmid, std::uint16_t asid) {
        return erase_if([vmid, asid](const TlbKey& key) {
            return key.vmid == vmid && key.asid == asid;
        });
    }

    std::size_t invalidate_s12_vmall(std::uint16_t vmid) {
        return erase_if([vmid](const TlbKey& key) { return key.vmid == vmid; });
    }

    std::size_t invalidate_all() {
        const auto removed = entries_.size();
        entries_.clear();
        stats_.invalidations += static_cast<std::uint64_t>(removed);
        return removed;
    }

private:
    template <typename Predicate>
    std::size_t erase_if(Predicate predicate) {
        std::size_t removed = 0U;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (predicate(it->first)) {
                it = entries_.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        stats_.invalidations += static_cast<std::uint64_t>(removed);
        return removed;
    }

    std::unordered_map<TlbKey, TlbEntry, TlbKeyHash> entries_{};
    TlbStats stats_{};
};

} // namespace smmuv3

#endif // SMMUV3_TLB_HPP
