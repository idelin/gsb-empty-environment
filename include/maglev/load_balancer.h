#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "maglev/backend.h"
#include "maglev/connection_tracker.h"
#include "maglev/flow.h"
#include "maglev/maglev_table.h"

namespace maglev {

class LoadBalancerSnapshot {
public:
    LoadBalancerSnapshot(std::uint64_t generation,
                         MaglevTable table,
                         std::vector<Backend> backends);

    [[nodiscard]] std::uint64_t generation() const noexcept {
        return generation_;
    }

    [[nodiscard]] const MaglevTable& table() const noexcept {
        return table_;
    }

    [[nodiscard]] bool contains(std::string_view backend_id) const noexcept;
    [[nodiscard]] bool is_reusable(std::string_view backend_id) const noexcept;
    [[nodiscard]] const std::vector<Backend>& backends() const noexcept {
        return backends_;
    }

private:
    [[nodiscard]] const Backend* find_backend(
        std::string_view backend_id) const noexcept;

    std::uint64_t generation_;
    MaglevTable table_;
    std::vector<Backend> backends_;
};

struct LoadBalancerOptions {
    std::uint32_t table_size{MaglevTable::kDefaultTableSize};
    ConnectionTrackerOptions connection_tracker{};
};

class LoadBalancer {
public:
    using Clock = ConnectionTracker::Clock;

    explicit LoadBalancer(LoadBalancerOptions options = {});

    // Builds the next table off the data path and publishes it by swapping one
    // atomic active-slot index. In-flight readers finish against their pinned
    // immutable snapshot.
    void update_backends(const std::vector<Backend>& backends);
    void set_backends(const std::vector<Backend>& backends) {
        update_backends(backends);
    }

    [[nodiscard]] std::optional<TrackDecision> process(
        const FlowKey& flow,
        const TcpFlags& flags,
        Clock::time_point now = Clock::now());

    // Pure Maglev selection for a new flow; connection affinity is not used.
    [[nodiscard]] std::optional<std::string> select_new(
        const FlowKey& flow) const;

    [[nodiscard]] std::shared_ptr<const LoadBalancerSnapshot> snapshot() const;
    [[nodiscard]] std::uint64_t generation() const;

    [[nodiscard]] std::size_t connection_count() const;
    [[nodiscard]] std::size_t connection_capacity() const noexcept;

private:
    class SnapshotRead {
    public:
        SnapshotRead(const LoadBalancer* owner,
                     std::uint32_t slot,
                     const LoadBalancerSnapshot* snapshot) noexcept
            : owner_(owner), slot_(slot), snapshot_(snapshot) {}

        ~SnapshotRead() {
            owner_->unpin_snapshot(slot_);
        }

        SnapshotRead(const SnapshotRead&) = delete;
        SnapshotRead& operator=(const SnapshotRead&) = delete;
        SnapshotRead(SnapshotRead&&) = delete;
        SnapshotRead& operator=(SnapshotRead&&) = delete;

        [[nodiscard]] const LoadBalancerSnapshot* get() const noexcept {
            return snapshot_;
        }

        [[nodiscard]] std::uint32_t slot() const noexcept {
            return slot_;
        }

    private:
        const LoadBalancer* owner_;
        std::uint32_t slot_;
        const LoadBalancerSnapshot* snapshot_;
    };

    [[nodiscard]] SnapshotRead pin_snapshot() const;
    void unpin_snapshot(std::uint32_t slot) const noexcept;
    void publish_snapshot(
        std::shared_ptr<const LoadBalancerSnapshot> next_snapshot);

    LoadBalancerOptions options_;
    ConnectionTracker connections_;
    mutable std::mutex update_mutex_;
    std::atomic<std::uint64_t> generation_;
    std::array<std::shared_ptr<const LoadBalancerSnapshot>, 2> snapshots_;
    mutable std::array<std::atomic<std::uint32_t>, 2> reader_counts_;
    std::atomic<std::uint32_t> active_slot_;
};

}  // namespace maglev
