#include "maglev/load_balancer.h"

#include <algorithm>
#include <stdexcept>
#include <thread>
#include <utility>

namespace maglev {

LoadBalancerSnapshot::LoadBalancerSnapshot(
    std::uint64_t generation,
    MaglevTable table,
    std::vector<Backend> backends)
    : generation_(generation),
      table_(std::move(table)),
      backends_(std::move(backends)) {
    std::sort(backends_.begin(), backends_.end(),
              [](const Backend& lhs, const Backend& rhs) {
                  return lhs.id < rhs.id;
              });
}

bool LoadBalancerSnapshot::contains(std::string_view backend_id) const noexcept {
    return find_backend(backend_id) != nullptr;
}

bool LoadBalancerSnapshot::is_reusable(
    std::string_view backend_id) const noexcept {
    const Backend* backend = find_backend(backend_id);
    if (backend == nullptr) {
        return false;
    }
    return backend->state != BackendState::DrainDead;
}

const Backend* LoadBalancerSnapshot::find_backend(
    std::string_view backend_id) const noexcept {
    const auto iterator = std::lower_bound(
        backends_.begin(), backends_.end(), backend_id,
        [](const Backend& backend, std::string_view id) {
            return std::string_view(backend.id) < id;
        });
    if (iterator == backends_.end() ||
        std::string_view(iterator->id) != backend_id) {
        return nullptr;
    }
    return &*iterator;
}

LoadBalancer::LoadBalancer(LoadBalancerOptions options)
    : options_(options),
      connections_(options_.connection_tracker),
      generation_(0U),
      snapshots_{
          std::make_shared<const LoadBalancerSnapshot>(
              0U,
              MaglevTable(options_.table_size),
              std::vector<Backend>{}),
          nullptr,
      },
      reader_counts_{},
      active_slot_(0U) {
    reader_counts_[0].store(0U, std::memory_order_relaxed);
    reader_counts_[1].store(0U, std::memory_order_relaxed);
}

void LoadBalancer::update_backends(const std::vector<Backend>& backends) {
    MaglevTable next_table(options_.table_size);
    next_table.build(backends);
    std::vector<Backend> next_backends = backends;

    std::lock_guard<std::mutex> lock(update_mutex_);
    const std::uint64_t next_generation =
        generation_.fetch_add(1U, std::memory_order_relaxed) + 1U;
    std::shared_ptr<const LoadBalancerSnapshot> next_snapshot =
        std::make_shared<const LoadBalancerSnapshot>(
            next_generation, std::move(next_table),
            std::move(next_backends));
    publish_snapshot(std::move(next_snapshot));
}

std::optional<TrackDecision> LoadBalancer::process(
    const FlowKey& flow,
    const TcpFlags& flags,
    Clock::time_point now) {
    const SnapshotRead current = pin_snapshot();
    const ConnectionTracker::SelectBackend select_backend =
        [&current](const FlowKey& key) -> std::optional<std::string> {
        const Backend* backend = current.get()->table().lookup(key);
        if (backend == nullptr) {
            return std::nullopt;
        }
        return backend->id;
    };
    const ConnectionTracker::BackendUsable backend_usable =
        [&current](const std::string& backend_id) {
        return current.get()->is_reusable(backend_id);
    };
    return connections_.process(flow, flags, now, select_backend,
                                backend_usable);
}

std::optional<std::string> LoadBalancer::select_new(
    const FlowKey& flow) const {
    const SnapshotRead current = pin_snapshot();
    const Backend* backend = current.get()->table().lookup(flow);
    if (backend == nullptr) {
        return std::nullopt;
    }
    return backend->id;
}

std::shared_ptr<const LoadBalancerSnapshot> LoadBalancer::snapshot() const {
    const SnapshotRead current = pin_snapshot();
    return snapshots_[current.slot()];
}

std::uint64_t LoadBalancer::generation() const {
    return generation_.load(std::memory_order_acquire);
}

std::size_t LoadBalancer::connection_count() const {
    return connections_.size();
}

std::size_t LoadBalancer::connection_capacity() const noexcept {
    return connections_.capacity();
}

LoadBalancer::SnapshotRead LoadBalancer::pin_snapshot() const {
    for (;;) {
        const std::uint32_t slot =
            active_slot_.load(std::memory_order_acquire);
        reader_counts_[slot].fetch_add(1U, std::memory_order_acq_rel);
        if (active_slot_.load(std::memory_order_acquire) == slot) {
            return SnapshotRead(this, slot, snapshots_[slot].get());
        }
        reader_counts_[slot].fetch_sub(1U, std::memory_order_release);
    }
}

void LoadBalancer::unpin_snapshot(std::uint32_t slot) const noexcept {
    reader_counts_[slot].fetch_sub(1U, std::memory_order_release);
}

void LoadBalancer::publish_snapshot(
    std::shared_ptr<const LoadBalancerSnapshot> next_snapshot) {
    const std::uint32_t current_slot =
        active_slot_.load(std::memory_order_relaxed);
    const std::uint32_t next_slot = current_slot ^ 1U;

    // New readers pin only the active slot. The inactive slot may still have
    // readers that raced with the previous publication, so wait for them
    // before replacing its shared_ptr and reclaiming the older snapshot.
    while (reader_counts_[next_slot].load(std::memory_order_acquire) != 0U) {
        std::this_thread::yield();
    }
    snapshots_[next_slot] = std::move(next_snapshot);
    active_slot_.store(next_slot, std::memory_order_release);
}

}  // namespace maglev
