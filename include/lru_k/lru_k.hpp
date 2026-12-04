// LRU-K engine for embeddable storage / cache middleware.
//
// Reference: E. J. O'Neil, P. E. O'Neil, G. Weikum,
// "The LRU-K Page Replacement Algorithm For Database Disk Buffering",
// ACM SIGMOD 1993.
//
// Header-only, C++17, standard library only. Time is an explicit
// caller-supplied logical clock (milliseconds); timestamps are expected to be
// non-decreasing for a given cache instance.

#ifndef LRU_K_LRU_K_HPP
#define LRU_K_LRU_K_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lru_k {

using Time = std::uint64_t;
using Weight = std::uint64_t;

struct Config {
    // LRU-K order, must be >= 1. K=1 is CRP-aware LRU.
    std::size_t k = 2;

    // Correlated Reference Period (ms). A reference satisfying
    // now - LAST(p) <= crp_ms is merged into the current correlated burst:
    // only LAST(p) advances; HIST(p) is not touched.
    Time crp_ms = 0;

    // Retained Information Period (ms). HIST metadata of an evicted page is
    // kept for this long so a revisit reuses it. 0 drops metadata on eviction.
    Time rip_ms = 0;

    // Physical byte capacity; 0 means unlimited. Entries carry explicit byte
    // weights, so one insertion may evict several pages.
    Weight capacity_bytes = 0;

    // Bound on retained history records (the bounded history table). Oldest
    // retained metadata is dropped first when exceeded. 0 means unbounded.
    // Resident records are never removed by this bound.
    std::size_t max_retained_history = 4096;
};

enum class LookupState : unsigned char { Absent, Resident, Retained };

struct Stats {
    std::uint64_t put_calls = 0;
    std::uint64_t resident_hits = 0;
    std::uint64_t retained_lookups = 0;
    std::uint64_t absent_lookups = 0;
    std::uint64_t correlated_merges = 0;
    std::uint64_t independent_advances = 0;
    std::uint64_t evictions = 0;
    std::uint64_t promotions = 0;
    std::uint64_t expired_purged = 0;
    std::uint64_t cap_dropped = 0;
    std::uint64_t rejected_oversize = 0;
    std::uint64_t pin_rejected = 0;
};

namespace detail {

inline Time elapsed(Time now, Time past) noexcept {
    return now >= past ? (now - past) : Time{0};
}

inline Time saturated_add(Time a, Time b) noexcept {
    if (a > std::numeric_limits<Time>::max() - b) {
        return std::numeric_limits<Time>::max();
    }
    return a + b;
}

}  // namespace detail

template <typename Key, typename Value,
          typename Hash = std::hash<Key>,
          typename KeyEqual = std::equal_to<Key>>
class LruKCache {
public:
    using key_type = Key;
    using value_type = Value;
    // Fired on eviction with the payload moved out (write-back / release).
    // The callback must not re-enter the cache.
    using EvictionCallback =
        std::function<void(const Key& key, Value&& value, Weight weight, Time now)>;

    explicit LruKCache(Config config = Config{}) : config_(config) {
        if (config_.k == 0) {
            throw std::invalid_argument("lru_k::Config::k must be >= 1");
        }
    }

    LruKCache(const LruKCache&) = delete;
    LruKCache& operator=(const LruKCache&) = delete;

    void set_eviction_callback(EvictionCallback callback) {
        eviction_callback_ = std::move(callback);
    }

    const Config& config() const noexcept { return config_; }
    const Stats& stats() const noexcept { return stats_; }

    // Insert or replace a resident entry. A retained key carries its HIST/LAST
    // forward and the promoting reference runs through the CRP state machine.
    // Returns false (no state change) when weight exceeds byte capacity.
    bool put(const Key& key, Value value, Weight weight, Time now) {
        if (config_.capacity_bytes != Weight{0} && weight > config_.capacity_bytes) {
            ++stats_.rejected_oversize;
            return false;
        }

        auto it = records_.find(key);
        if (it == records_.end()) {
            Record record(config_.k, weight, next_id_++);
            record.resident = true;
            record.value.emplace(std::move(value));
            init_reference(record, now);
            records_.emplace(key, std::move(record));
            used_bytes_ += weight;
            ++stats_.put_calls;
            enforce_capacity(now);
            return true;
        }

        Record& record = it->second;
        if (record.resident) {
            used_bytes_ = used_bytes_ - record.weight + weight;
            record.weight = weight;
            record.value.emplace(std::move(value));
            note_reference(record, now);
            ++stats_.put_calls;
            enforce_capacity(now);
            return true;
        }

        // Retained history hit: promote into a physical frame.
        const bool expired =
            record.retain_until != Time{0} && now > record.retain_until;
        record.resident = true;
        record.weight = weight;
        record.evicted_at = 0;
        record.retain_until = 0;
        record.pin_count = 0;
        record.value.emplace(std::move(value));
        used_bytes_ += weight;
        ++stats_.put_calls;

        if (expired) {
            // RIP elapsed without a purge run: the old control block is no
            // longer justified, start a fresh one.
            init_reference(record, now);
        } else {
            note_reference(record, now);
            ++stats_.promotions;
        }
        enforce_capacity(now);
        return true;
    }

    // Record a resident read (CRP merge) and return the mutable payload.
    // nullptr means absent or retained-only; call lookup() to distinguish.
    Value* touch(const Key& key, Time now) {
        auto it = records_.find(key);
        if (it == records_.end()) {
            ++stats_.absent_lookups;
            return nullptr;
        }
        Record& record = it->second;
        if (!record.resident) {
            ++stats_.retained_lookups;
            return nullptr;
        }
        note_reference(record, now);
        ++stats_.resident_hits;
        return record.value.has_value() ? &*record.value : nullptr;
    }

    // Read-only payload access without recording a reference.
    const Value* find_value(const Key& key) const {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident ||
            !it->second.value.has_value()) {
            return nullptr;
        }
        return &*it->second.value;
    }

    LookupState lookup(const Key& key) const {
        auto it = records_.find(key);
        if (it == records_.end()) {
            return LookupState::Absent;
        }
        return it->second.resident ? LookupState::Resident : LookupState::Retained;
    }

    bool contains(const Key& key) const {
        return lookup(key) == LookupState::Resident;
    }

    bool has_history(const Key& key) const {
        return records_.find(key) != records_.end();
    }

    // Pin a resident page; pins are counted. Pinning absent/retained fails.
    bool pin(const Key& key) {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident) {
            ++stats_.pin_rejected;
            return false;
        }
        ++it->second.pin_count;
        return true;
    }

    bool unpin(const Key& key) {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident) {
            return false;
        }
        if (it->second.pin_count > 0) {
            --it->second.pin_count;
        }
        return true;
    }

    bool is_pinned(const Key& key) const { return pin_count(key) > 0; }

    std::size_t pin_count(const Key& key) const {
        auto it = records_.find(key);
        return it == records_.end() ? 0U : it->second.pin_count;
    }

    // One victim selection + eviction at now. Nullopt when no eligible victim
    // exists (all resident pages pinned or inside the CRP protection window).
    std::optional<Key> evict_one(Time now) {
        auto it = select_victim(now);
        if (it == records_.end()) {
            return std::nullopt;
        }
        Key evicted_key = it->first;
        evict_record(it, now);
        return evicted_key;
    }

    // RIP demon: remove retained blocks past their deadline. Resident HIST is
    // never affected. Returns the number of records removed.
    std::size_t purge_expired(Time now) {
        std::size_t removed = 0;
        for (auto it = records_.begin(); it != records_.end();) {
            const Record& record = it->second;
            if (!record.resident && record.retain_until != Time{0} &&
                now > record.retain_until) {
                it = records_.erase(it);
                ++removed;
                ++stats_.expired_purged;
            } else {
                ++it;
            }
        }
        enforce_retained_cap();
        return removed;
    }

    void clear() noexcept {
        records_.clear();
        used_bytes_ = 0;
    }

    std::size_t size() const noexcept { return resident_count(); }
    std::size_t tracked_count() const noexcept { return records_.size(); }

    std::size_t retained_count() const noexcept {
        std::size_t count = 0;
        for (const auto& entry : records_) {
            if (!entry.second.resident) {
                ++count;
            }
        }
        return count;
    }

    Weight used_bytes() const noexcept { return used_bytes_; }

    // Exact HIST(p) ring: [0] newest independent reference, [K-1] K-th most
    // recent; never-used slots are zero. Nullptr if the key is unknown.
    const std::vector<Time>* history(const Key& key) const {
        auto it = records_.find(key);
        return it == records_.end() ? nullptr : &it->second.hist;
    }

    Time last_access(const Key& key) const {
        auto it = records_.find(key);
        return it == records_.end() ? Time{0} : it->second.last;
    }

    // RIP deadline of a retained record; 0 for resident/absent keys.
    Time retain_deadline(const Key& key) const {
        auto it = records_.find(key);
        if (it == records_.end() || it->second.resident) {
            return Time{0};
        }
        return it->second.retain_until;
    }

    std::vector<Key> keys() const {
        std::vector<Key> result;
        result.reserve(records_.size());
        for (const auto& entry : records_) {
            result.push_back(entry.first);
        }
        return result;
    }

    std::vector<Key> resident_keys() const {
        std::vector<Key> result;
        for (const auto& entry : records_) {
            if (entry.second.resident) {
                result.push_back(entry.first);
            }
        }
        return result;
    }

private:
    struct Record {
        std::vector<Time> hist;  // length K shift register, head at [0]
        Time last = 0;           // LAST(p), includes correlated references
        Time evicted_at = 0;     // eviction time for retained records
        Time retain_until = 0;   // RIP deadline for retained records
        std::uint64_t id = 0;    // monotonic id for deterministic final tie-break
        Weight weight = 0;       // byte weight while resident
        std::size_t independent = 0;  // independent references recorded (<= K)
        std::size_t pin_count = 0;
        bool resident = false;
        std::optional<Value> value;

        Record(std::size_t k, Weight entry_weight, std::uint64_t record_id)
            : hist(k, Time{0}), id(record_id), weight(entry_weight) {}
    };

    using Map = std::unordered_map<Key, Record, Hash, KeyEqual>;

    std::size_t resident_count() const noexcept {
        std::size_t count = 0;
        for (const auto& entry : records_) {
            if (entry.second.resident) {
                ++count;
            }
        }
        return count;
    }

    bool crp_protected(const Record& record, Time now) const {
        if (record.last == Time{0}) {
            return false;
        }
        // Eligible victims require now - LAST(p) > CRP (paper Figure 2.1);
        // pages still inside the window are skipped.
        return detail::elapsed(now, record.last) <= config_.crp_ms;
    }

    // Paper-compatible CRP update. On a non-correlated reference:
    //   correl_period = LAST(p) - HIST(p)[0]
    //   for i = K-1 .. 1: HIST(p)[i] = HIST(p)[i-1] + correl_period
    //   HIST(p)[0] = now
    // The descending in-place order shifts the pre-update ring (the paper's
    // "shift-accumulate" of the closed correlated segment length). Only the
    // `independent` valid entries are moved, so unfilled slots stay zero and
    // HIST(p)[K-1] == 0 exactly while fewer than K independent references
    // have been seen (the task's eviction convention).
    void advance_independent(Record& record, Time now) {
        const Time correl_period =
            record.last >= record.hist[0] ? record.last - record.hist[0] : Time{0};
        const std::size_t shift =
            record.independent < config_.k ? record.independent : config_.k - 1;
        for (std::size_t i = shift; i >= 1; --i) {
            record.hist[i] =
                detail::saturated_add(record.hist[i - 1], correl_period);
        }
        record.hist[0] = now;
        if (record.independent < config_.k) {
            ++record.independent;
        }
    }

    void init_reference(Record& record, Time now) {
        std::fill(record.hist.begin(), record.hist.end(), Time{0});
        record.hist[0] = now;
        record.last = now;
        record.independent = 1;
        ++stats_.independent_advances;
    }

    void note_reference(Record& record, Time now) {
        if (record.last != Time{0} &&
            detail::elapsed(now, record.last) <= config_.crp_ms) {
            // Correlated burst reference: update LAST only; HIST is frozen.
            record.last = now;
            ++stats_.correlated_merges;
            return;
        }
        advance_independent(record, now);
        record.last = now;
        ++stats_.independent_advances;
    }

    static bool victim_before(const Record& candidate, const Record& current) {
        // Primary: smallest backward K-distance stamp HIST[K-1]. A zero stamp
        // marks fewer than K independent references and is evicted first.
        if (candidate.hist.back() != current.hist.back()) {
            return candidate.hist.back() < current.hist.back();
        }
        // Secondary for the zero class (and equal stamps): oldest HIST[0].
        if (candidate.hist.front() != current.hist.front()) {
            return candidate.hist.front() < current.hist.front();
        }
        // Deterministic final tie-break.
        return candidate.id < current.id;
    }

    typename Map::iterator select_victim(Time now) {
        typename Map::iterator best = records_.end();
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            const Record& record = it->second;
            if (!record.resident || record.pin_count != 0 ||
                crp_protected(record, now)) {
                continue;
            }
            if (best == records_.end() || victim_before(it->second, best->second)) {
                best = it;
            }
        }
        return best;
    }

    static bool retained_older(const Record& a, const Record& b) {
        if (a.evicted_at != b.evicted_at) {
            return a.evicted_at < b.evicted_at;
        }
        return a.id < b.id;
    }

    // Enforce the bounded retained-history table by dropping the oldest
    // retained control blocks. Resident records are never considered.
    void enforce_retained_cap() {
        if (config_.max_retained_history == 0) {
            return;
        }
        while (retained_count() > config_.max_retained_history) {
            typename Map::iterator oldest = records_.end();
            for (auto it = records_.begin(); it != records_.end(); ++it) {
                const Record& record = it->second;
                if (!record.resident &&
                    (oldest == records_.end() ||
                     retained_older(record, oldest->second))) {
                    oldest = it;
                }
            }
            if (oldest == records_.end()) {
                break;
            }
            records_.erase(oldest);
            ++stats_.cap_dropped;
        }
    }

    void evict_record(typename Map::iterator it, Time now) {
        Key evicted_key = it->first;
        Record& record = it->second;
        const Weight freed_weight = record.weight;
        used_bytes_ = used_bytes_ >= freed_weight ? used_bytes_ - freed_weight : 0;
        ++stats_.evictions;

        if (eviction_callback_) {
            Value payload = std::move(*record.value);
            record.value.reset();
            eviction_callback_(evicted_key, std::move(payload), freed_weight, now);
        } else {
            record.value.reset();
        }

        if (config_.rip_ms == 0) {
            records_.erase(it);
            return;
        }

        // Keep the policy control block as retained history inside RIP.
        record.resident = false;
        record.pin_count = 0;
        record.evicted_at = now;
        record.retain_until = detail::saturated_add(now, config_.rip_ms);
        enforce_retained_cap();
    }

    void enforce_capacity(Time now) {
        if (config_.capacity_bytes == 0) {
            return;
        }
        while (used_bytes_ > config_.capacity_bytes) {
            typename Map::iterator victim = select_victim(now);
            if (victim == records_.end()) {
                // Every resident page is pinned or CRP-protected; the budget is
                // a best-effort boundary under explicit pin/protection.
                break;
            }
            evict_record(victim, now);
        }
    }

    Config config_;
    Stats stats_;
    EvictionCallback eviction_callback_;
    Map records_;
    Weight used_bytes_ = 0;
    std::uint64_t next_id_ = 1;
};

}  // namespace lru_k

#endif  // LRU_K_LRU_K_HPP
