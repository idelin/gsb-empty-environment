#pragma once

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace gre {

struct ReorderConfig {
    // Maximum number of missing sequence numbers tolerated behind the
    // in-order frontier before the window is force-advanced.
    std::uint32_t max_window_size = 64;
    // Virtual-clock timeout in the same unit as the ticks supplied by the
    // caller. A gap is force-advanced once the oldest buffered packet for it
    // has waited this long.
    std::uint64_t timeout_ticks = 1000;
};

enum class ReorderStatus {
    kDelivered = 0,  // In-order delivery (possibly after advancing over a gap)
    kBuffered,       // Future sequence number held in the reorder buffer
    kDuplicate,      // Replay of an already delivered or buffered sequence
    kOverflow,       // Outside the bounded window; frontier advanced, packet dropped
    kTimeoutLoss     // A gap was advanced because the virtual-clock timeout expired
};

inline const char* to_string(ReorderStatus s) noexcept {
    switch (s) {
        case ReorderStatus::kDelivered:   return "delivered";
        case ReorderStatus::kBuffered:    return "buffered";
        case ReorderStatus::kDuplicate:   return "duplicate";
        case ReorderStatus::kOverflow:    return "overflow";
        case ReorderStatus::kTimeoutLoss: return "timeout-loss";
    }
    return "unknown";
}

struct ReorderEvent {
    std::uint32_t key = 0;
    std::uint32_t sequence = 0;
    std::vector<std::uint8_t> payload;
};

struct ReorderResult {
    ReorderStatus status = ReorderStatus::kBuffered;
    // Packets released in strict sequence order during this call.
    std::vector<ReorderEvent> delivered;
    // Sequence numbers declared lost (window overflow or timeout).
    std::uint32_t lost = 0;
    // True when a timeout-driven advance happened during this call.
    bool timeout_advanced = false;
};

struct ReorderStats {
    std::uint64_t received = 0;
    std::uint64_t delivered = 0;
    std::uint64_t buffered = 0;
    std::uint64_t duplicates = 0;
    std::uint64_t overflow_drops = 0;
    std::uint64_t lost_packets = 0;
    std::uint64_t timeout_advances = 0;
    std::size_t active_keys = 0;
};

namespace detail {

// Forward distance on the mod-2^32 sequence-number ring, computed in 64-bit
// arithmetic so wrap-around at the 32-bit boundary is preserved.
inline std::uint64_t seq_forward_distance(std::uint32_t from,
                                          std::uint32_t to) noexcept {
    return (static_cast<std::uint64_t>(to) +
            (UINT64_C(1) << 32) -
            static_cast<std::uint64_t>(from)) &
           0xFFFFFFFFull;
}

struct PendingPacket {
    std::vector<std::uint8_t> payload;
    std::uint64_t arrival_tick = 0;
};

struct KeyState {
    bool initialized = false;
    // Next sequence number expected for in-order delivery.
    std::uint32_t base = 0;
    // Keyed by absolute sequence number; unsigned ordering follows the
    // mod-2^32 ring and keeps wrap-around traversal correct.
    std::map<std::uint32_t, PendingPacket> pending;
};

}  // namespace detail

// Per-Key bounded reorder buffer over 32-bit sequence numbers modulo 2^32.
// Time is injected by the caller (virtual clock), making the class fully
// deterministic with no threading or OS dependencies.
class ReorderWindow {
public:
    explicit ReorderWindow(ReorderConfig config = {})
        : config_(config) {
        if (config_.max_window_size == 0) {
            config_.max_window_size = 1;
        }
    }

    const ReorderConfig& config() const noexcept { return config_; }

    ReorderResult ingest(std::uint32_t key,
                         std::uint32_t sequence,
                         const std::uint8_t* payload,
                         std::size_t payload_length,
                         std::uint64_t now_tick) {
        ReorderResult result;
        ++stats_.received;

        detail::KeyState& state = states_[key];
        if (!state.initialized) {
            state.initialized = true;
            state.base = sequence + 1;
            result.delivered.push_back(
                make_event(key, sequence, payload, payload_length));
            result.status = ReorderStatus::kDelivered;
            ++stats_.delivered;
            stats_.active_keys = states_.size();
            return result;
        }

        apply_timeouts(state, key, now_tick, result);

        const std::uint64_t dist =
            detail::seq_forward_distance(state.base, sequence);
        if (dist > half_ring) {
            // Stale replay that wrapped behind the frontier on the mod-2^32
            // ring (forward distance beyond half of the sequence space).
            result.status = ReorderStatus::kDuplicate;
            ++stats_.duplicates;
            return result;
        }

        if (state.pending.find(sequence) != state.pending.end()) {
            // Re-transmission of a sequence already held in the buffer.
            result.status = ReorderStatus::kDuplicate;
            ++stats_.duplicates;
            return result;
        }

        if (dist > static_cast<std::uint64_t>(config_.max_window_size) + 1) {
            // Genuine far-future jump: the gap exceeds the bounded window, so
            // force the frontier to this packet and count every skipped seq.
            result.status = ReorderStatus::kOverflow;
            ++stats_.overflow_drops;
            advance_frontier(state, key, sequence, result);
            detail::PendingPacket packet;
            if (payload != nullptr && payload_length > 0) {
                packet.payload.assign(payload, payload + payload_length);
            }
            packet.arrival_tick = now_tick;
            state.pending.emplace(sequence, std::move(packet));
            ++stats_.buffered;
            drain(state, key, result);
        } else {
            detail::PendingPacket packet;
            if (payload != nullptr && payload_length > 0) {
                packet.payload.assign(payload, payload + payload_length);
            }
            packet.arrival_tick = now_tick;
            state.pending.emplace(sequence, std::move(packet));
            ++stats_.buffered;
            result.status = ReorderStatus::kBuffered;
            drain(state, key, result);
            if (!result.delivered.empty()) {
                result.status = ReorderStatus::kDelivered;
            }
        }

        if (result.timeout_advanced && result.status == ReorderStatus::kBuffered) {
            result.status = ReorderStatus::kTimeoutLoss;
        }
        stats_.active_keys = states_.size();
        return result;
    }

    ReorderResult ingest(std::uint32_t key,
                         std::uint32_t sequence,
                         const std::vector<std::uint8_t>& payload,
                         std::uint64_t now_tick) {
        return ingest(key, sequence, payload.data(), payload.size(), now_tick);
    }

    // Expire timed-out gaps for every Key even without new arrivals.
    ReorderResult poll(std::uint64_t now_tick) {
        ReorderResult result;
        for (auto& entry : states_) {
            if (entry.second.initialized) {
                apply_timeouts(entry.second, entry.first, now_tick, result);
            }
        }
        if (result.timeout_advanced) {
            result.status = ReorderStatus::kTimeoutLoss;
        }
        stats_.active_keys = states_.size();
        return result;
    }

    const ReorderStats& stats() const noexcept { return stats_; }

    std::size_t buffered_count(std::uint32_t key) const {
        auto it = states_.find(key);
        return it == states_.end() ? 0 : it->second.pending.size();
    }

    void reset() {
        states_.clear();
        stats_ = ReorderStats{};
    }

private:
    static constexpr std::uint64_t half_ring = UINT64_C(1) << 31;

    static ReorderEvent make_event(std::uint32_t key,
                                   std::uint32_t sequence,
                                   const std::uint8_t* payload,
                                   std::size_t payload_length) {
        ReorderEvent event;
        event.key = key;
        event.sequence = sequence;
        if (payload != nullptr && payload_length > 0) {
            event.payload.assign(payload, payload + payload_length);
        }
        return event;
    }

    // Moves the frontier to target_sequence, counting every missing sequence
    // number in between as lost. Buffered packets below the target are dropped.
    void advance_frontier(detail::KeyState& state,
                          std::uint32_t key,
                          std::uint32_t target_sequence,
                          ReorderResult& result) {
        const std::uint64_t gap =
            detail::seq_forward_distance(state.base, target_sequence);
        std::uint32_t dropped_buffered = 0;
        for (auto it = state.pending.begin(); it != state.pending.end();) {
            const std::uint64_t d =
                detail::seq_forward_distance(state.base, it->first);
            if (d < gap) {
                ++dropped_buffered;
                it = state.pending.erase(it);
            } else {
                break;
            }
        }
        // base, base+1, ..., target-1 are all missing: that is `gap` numbers.
        const std::uint32_t lost = static_cast<std::uint32_t>(gap);
        result.lost += lost;
        stats_.lost_packets += lost;
        stats_.buffered -= dropped_buffered;
        state.base = target_sequence;
        (void)key;
    }

    // Delivers every contiguous packet starting at the current frontier.
    void drain(detail::KeyState& state,
               std::uint32_t key,
               ReorderResult& result) {
        while (!state.pending.empty()) {
            auto it = state.pending.begin();
            if (it->first != state.base) {
                break;
            }
            result.delivered.push_back(
                make_event(key, it->first, it->second.payload.data(),
                           it->second.payload.size()));
            ++stats_.delivered;
            state.base = it->first + 1;
            state.pending.erase(it);
        }
    }

    void apply_timeouts(detail::KeyState& state,
                        std::uint32_t key,
                        std::uint64_t now_tick,
                        ReorderResult& result) {
        while (!state.pending.empty() &&
               state.pending.begin()->first != state.base) {
            const auto oldest = state.pending.begin();
            if (now_tick < oldest->second.arrival_tick ||
                now_tick - oldest->second.arrival_tick < config_.timeout_ticks) {
                break;
            }
            result.timeout_advanced = true;
            ++stats_.timeout_advances;
            // Advance to the oldest buffered packet, declaring the gap lost,
            // then drain it and any now-contiguous successors.
            const std::uint32_t target = oldest->first;
            advance_frontier(state, key, target, result);
            drain(state, key, result);
        }
    }

    ReorderConfig config_;
    std::unordered_map<std::uint32_t, detail::KeyState> states_;
    ReorderStats stats_;
};

}  // namespace gre
