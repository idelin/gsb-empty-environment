#pragma once

#include <condition_variable>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "interval_tree.hpp"

namespace rdma_sim {

// Userspace model of the kernel mmu_notifier contract:
//   * invalidate_range_start() publishes an active interval and bumps a
//     monotonically increasing sequence number;
//   * invalidate_range_end() retires the interval and bumps the sequence
//     number again so in-flight fault fillers observe a change either way;
//   * ODP fault fillers sample notifier_seq before reading the page table and
//     revalidate it under the shared fence before committing a NIC mapping.
class MmuNotifier {
public:
    using ListenerFn = void (*)(void* ctx, std::uint64_t start,
                                std::uint64_t end, bool starting);

    struct Listener {
        ListenerFn fn{nullptr};
        void* ctx{nullptr};
    };

    void add_listener(Listener listener) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        listeners_.push_back(listener);
    }

    std::uint64_t sample_seq() const noexcept {
        return seq_.load(std::memory_order_acquire);
    }

    bool range_active(std::uint64_t start, std::uint64_t end) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        return tree_.overlaps_any(start, end);
    }

    // Number of currently active (nested) invalidations whose interval
    // overlaps [start, end). Zero means no mmu_notifier sequence is in flight
    // over that address range.
    std::uint32_t active_count(std::uint64_t start, std::uint64_t end) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        return tree_.active_count(start, end);
    }

    // Fence used by the ODP fault filler at NIC-mapping commit time. Returns
    // true only when no invalidation overlaps [start, end) and the sequence
    // number is still exactly the value sampled before resolving the page.
    bool commit_fence(std::uint64_t start, std::uint64_t end,
                      std::uint64_t sampled_seq) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        if (tree_.overlaps_any(start, end)) {
            return false;
        }
        return seq_.load(std::memory_order_relaxed) == sampled_seq;
    }

    void invalidate_range_start(std::uint64_t start, std::uint64_t end) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        bump_seq_locked();
        tree_.add(start, end);
        notify_locked(start, end, true);
    }

    void invalidate_range_end(std::uint64_t start, std::uint64_t end) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        tree_.remove(start, end);
        bump_seq_locked();
        notify_locked(start, end, false);
        if (tree_.empty()) {
            idle_cv_.notify_all();
        }
    }

    // Blocks until every invalidate_range_start has a matching end. Used by
    // audit code that needs a quiescent address space before final checks.
    void wait_idle() const {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        idle_cv_.wait(lock, [this]() { return tree_.empty(); });
    }

private:
    void bump_seq_locked() { seq_.fetch_add(1U, std::memory_order_release); }

    void notify_locked(std::uint64_t start, std::uint64_t end,
                       bool starting) const {
        for (const Listener& listener : listeners_) {
            listener.fn(listener.ctx, start, end, starting);
        }
    }

    mutable std::shared_mutex mutex_;
    mutable std::condition_variable_any idle_cv_;
    IntervalTree tree_;
    std::atomic<std::uint64_t> seq_{0};
    std::vector<Listener> listeners_;
};

}  // namespace rdma_sim
