#include "tcfq/tcfq.hpp"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <queue>
#include <utility>
#include <vector>

namespace tcfq {

namespace {

std::uint64_t splitmix64(std::uint64_t value) noexcept {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

// ceil(bytes * 1e9 / bytes_per_second) in nanoseconds. Uses 128-bit arithmetic
// when available so even oversized packet/rate products cannot overflow.
Nanoseconds pacing_duration_ns(std::uint32_t size_bytes,
                               RateBytesPerSecond bytes_per_second) noexcept {
    if (bytes_per_second == 0) {
        return 0; // No pacing rate configured -> zero serialization delay.
    }
#if defined(__SIZEOF_INT128__)
    const __uint128_t numerator =
        static_cast<__uint128_t>(size_bytes) * 1'000'000'000ULL;
    const __uint128_t duration =
        (numerator + bytes_per_second - 1) / bytes_per_second;
    if (duration > static_cast<__uint128_t>(std::numeric_limits<Nanoseconds>::max())) {
        return std::numeric_limits<Nanoseconds>::max();
    }
    return static_cast<Nanoseconds>(duration);
#else
    const std::uint64_t numerator =
        static_cast<std::uint64_t>(size_bytes) * 1'000'000'000ULL;
    return static_cast<Nanoseconds>(
        (numerator + bytes_per_second - 1) / bytes_per_second);
#endif
}

} // namespace

std::size_t FlowKeyHash::operator()(const FlowKey& key) const noexcept {
    // Field-wise FNV-1a so struct padding can never influence the hash.
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    const auto mix_byte = [&](std::uint8_t byte) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= 0x100000001b3ULL;
    };
    const auto mix_u16 = [&](std::uint16_t value) {
        mix_byte(static_cast<std::uint8_t>(value & 0xffu));
        mix_byte(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    };
    const auto mix_u32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            mix_byte(static_cast<std::uint8_t>((value >> shift) & 0xffu));
        }
    };
    mix_u32(key.src_addr);
    mix_u32(key.dst_addr);
    mix_u16(key.src_port);
    mix_u16(key.dst_port);
    mix_byte(key.protocol);
    return static_cast<std::size_t>(splitmix64(hash));
}

namespace {

struct QueuedPacket {
    Packet packet;
    Nanoseconds edt_ns = 0;
};

enum class Placement : std::uint8_t {
    Idle = 0,     // no queued packets, not resident in any queue/heap
    NewQueue = 1, // resident in the strict-priority new-flow FIFO
    OldQueue = 2, // resident in the quantum round-robin old-flow FIFO
    Throttled = 3 // head EDT lies in the future, resident in the min-heap
};

struct Flow {
    FlowId id = 0;
    FlowKey key{};
    std::deque<QueuedPacket> packets;

    RateBytesPerSecond local_rate_bps = 0;
    ByteCount deficit_bytes = 0; // carried DRR deficit (bytes)

    bool established = false; // false -> new tier, true -> old polling tier
    bool turn_open = false;   // a DRR quantum has been granted for this turn
    Placement placement = Placement::Idle;
    std::uint64_t heap_generation = 0;

    Nanoseconds edt_cursor_ns = 0; // EDT chain cursor for rate-derived pkts

    std::uint64_t packets_enqueued = 0;
    ByteCount bytes_enqueued = 0;
    std::uint64_t packets_sent = 0;
    ByteCount bytes_sent = 0;
    std::uint64_t horizon_drops = 0;
};

// Entry of the throttle min-heap. One live entry per throttled flow; the
// generation counter invalidates stale snapshots defensively.
struct ThrottleEntry {
    Nanoseconds edt_ns = 0;
    FlowId flow_id = 0;
    std::uint64_t generation = 0;
};

struct ThrottleEntryCompare {
    // `priority_queue` treats a comparator as a max-heap predicate; this
    // ordering (smallest EDT first) yields a min-heap keyed by departure time.
    bool operator()(const ThrottleEntry& lhs, const ThrottleEntry& rhs) const {
        if (lhs.edt_ns != rhs.edt_ns) {
            return lhs.edt_ns > rhs.edt_ns;
        }
        if (lhs.flow_id != rhs.flow_id) {
            return lhs.flow_id > rhs.flow_id;
        }
        return lhs.generation > rhs.generation;
    }
};

std::size_t round_up_power_of_two(std::size_t requested) {
    std::size_t count = requested < 16 ? 16 : requested;
    std::size_t power_of_two = 1;
    while (power_of_two < count) {
        power_of_two <<= 1;
    }
    return power_of_two;
}

} // namespace

struct FqScheduler::Impl {
    Config config;
    Nanoseconds now_ns = 0;

    FlowId next_flow_id = 1;
    PacketId next_packet_id = 1;

    // Five-tuple hash buckets: each bucket is a chaining list of flow ids.
    std::vector<std::vector<FlowId>> buckets;
    std::size_t bucket_mask = 0;

    // Flow records owned here; indexed by (flow id - 1). `unique_ptr` keeps
    // Flow addresses stable when the vector grows.
    std::vector<std::unique_ptr<Flow>> flows;

    // Active queues (FIFO of flow ids). A flow is in exactly one of these or
    // in the throttle heap or idle.
    std::deque<FlowId> new_flows;
    std::deque<FlowId> old_flows;

    // Future-EDT throttled flows, ordered by head packet departure time.
    std::priority_queue<ThrottleEntry, std::vector<ThrottleEntry>,
                        ThrottleEntryCompare>
        throttled;

    std::uint64_t total_packets_enqueued = 0;
    ByteCount total_bytes_enqueued = 0;
    std::uint64_t total_packets_sent = 0;
    ByteCount total_bytes_sent = 0;
    std::uint64_t total_horizon_drops = 0;
    std::uint64_t total_invalid_drops = 0;
    std::uint64_t total_limit_drops = 0;
    std::uint64_t total_throttle_releases = 0;
    std::uint64_t total_rr_rotations = 0;
    std::size_t queued_packet_count = 0;
    ByteCount queued_byte_count = 0;

    explicit Impl(Config cfg) : config(std::move(cfg)) {
        if (config.quantum_bytes == 0) {
            config.quantum_bytes = 1;
        }
        if (config.initial_quantum_bytes == 0) {
            config.initial_quantum_bytes = 1;
        }
        if (config.horizon_ns < 0) {
            config.horizon_ns = 0;
        }
        const std::size_t bucket_count = round_up_power_of_two(config.hash_bucket_count);
        buckets.assign(bucket_count, {});
        bucket_mask = bucket_count - 1;
    }

    std::size_t bucket_index(const FlowKey& key) const {
        return FlowKeyHash{}(key) & bucket_mask;
    }

    Flow* find_flow(const FlowKey& key) {
        const std::size_t index = bucket_index(key);
        for (FlowId id : buckets[index]) {
            Flow* candidate = flows[id - 1].get();
            if (candidate != nullptr && candidate->key == key) {
                return candidate;
            }
        }
        return nullptr;
    }

    Flow* create_flow(const FlowKey& key) {
        const FlowId id = next_flow_id++;
        auto flow = std::make_unique<Flow>();
        flow->id = id;
        flow->key = key;
        Flow* raw = flow.get();
        flows.push_back(std::move(flow));
        buckets[bucket_index(key)].push_back(id);
        return raw;
    }

    Flow* flow_by_id(FlowId id) {
        if (id == 0 || id > flows.size()) {
            return nullptr;
        }
        return flows[id - 1].get();
    }

    RateBytesPerSecond effective_rate(const Flow& flow) const {
        RateBytesPerSecond rate = flow.local_rate_bps;
        if (config.port_max_rate_bps != 0) {
            if (rate == 0 || config.port_max_rate_bps < rate) {
                rate = config.port_max_rate_bps;
            }
        }
        return rate;
    }

    std::uint32_t turn_quantum(const Flow& flow) const {
        return flow.established ? config.quantum_bytes
                                : config.initial_quantum_bytes;
    }

    // Insert an idle flow into the active tier or the throttle heap according
    // to the EDT of its head packet.
    void activate_flow(Flow& flow, Nanoseconds head_edt, Nanoseconds now) {
        if (head_edt <= now) {
            flow.placement = flow.established ? Placement::OldQueue
                                              : Placement::NewQueue;
            flow.turn_open = false;
            if (flow.established) {
                old_flows.push_back(flow.id);
            } else {
                new_flows.push_back(flow.id);
            }
        } else {
            flow.placement = Placement::Throttled;
            flow.turn_open = false;
            ++flow.heap_generation;
            throttled.push(ThrottleEntry{head_edt, flow.id, flow.heap_generation});
        }
    }

    // Remove `flow` from the front of its active scheduler queue.
    void remove_active_front(Flow& flow) {
        if (flow.placement == Placement::NewQueue) {
            if (!new_flows.empty() && new_flows.front() == flow.id) {
                new_flows.pop_front();
            }
        } else if (flow.placement == Placement::OldQueue) {
            if (!old_flows.empty() && old_flows.front() == flow.id) {
                old_flows.pop_front();
            }
        }
    }

    // Move a budget-blocked front flow to the tail of its polling tier.
    // A new flow that has exhausted its initial-quantum turn is promoted to
    // the old round-robin queue (the tc-fq new->old transition).
    void rotate_blocked_flow(Flow& flow) {
        if (flow.placement == Placement::NewQueue) {
            remove_active_front(flow);
            flow.established = true;
            flow.placement = Placement::OldQueue;
            old_flows.push_back(flow.id);
        } else if (flow.placement == Placement::OldQueue) {
            remove_active_front(flow);
            flow.placement = Placement::OldQueue;
            old_flows.push_back(flow.id);
        }
        ++total_rr_rotations;
    }

    // The head packet of a front flow is still in the future: park the flow
    // in the throttle min-heap until its EDT arrives.
    void throttle_front_flow(Flow& flow, Nanoseconds head_edt) {
        remove_active_front(flow);
        flow.turn_open = false;
        flow.placement = Placement::Throttled;
        ++flow.heap_generation;
        throttled.push(ThrottleEntry{head_edt, flow.id, flow.heap_generation});
    }

    std::size_t release_due(Nanoseconds now) {
        if (now > now_ns) {
            now_ns = now;
        }
        std::size_t released = 0;
        while (!throttled.empty()) {
            const ThrottleEntry top = throttled.top();
            if (top.edt_ns > now_ns) {
                break;
            }
            throttled.pop();
            Flow* flow = flow_by_id(top.flow_id);
            if (flow == nullptr) {
                continue;
            }
            if (flow->placement != Placement::Throttled ||
                flow->heap_generation != top.generation) {
                continue; // stale entry
            }
            if (flow->packets.empty()) {
                flow->placement = Placement::Idle;
                continue;
            }
            flow->placement = flow->established ? Placement::OldQueue
                                                 : Placement::NewQueue;
            flow->turn_open = false;
            if (flow->established) {
                old_flows.push_back(flow->id);
            } else {
                new_flows.push_back(flow->id);
            }
            ++total_throttle_releases;
            ++released;
        }
        return released;
    }

    // Pick the next flow to service: strict new-flow tier first, then the old
    // round-robin tier. Returns the flow at the chosen queue front.
    Flow* pick_front_flow() {
        while (!new_flows.empty()) {
            Flow* flow = flow_by_id(new_flows.front());
            if (flow != nullptr && flow->placement == Placement::NewQueue) {
                return flow;
            }
            new_flows.pop_front(); // defensive: stale linkage
        }
        while (!old_flows.empty()) {
            Flow* flow = flow_by_id(old_flows.front());
            if (flow != nullptr && flow->placement == Placement::OldQueue) {
                return flow;
            }
            old_flows.pop_front(); // defensive: stale linkage
        }
        return nullptr;
    }

    EnqueueResult enqueue_packet(const Packet& packet) {
        EnqueueResult result;
        result.horizon_drops_total = total_horizon_drops;

        if (packet.size_bytes == 0 || packet.size_bytes > config.max_packet_bytes) {
            ++total_invalid_drops;
            result.status = EnqueueStatus::DroppedInvalidPacket;
            return result;
        }
        if (config.max_queued_packets != 0 &&
            queued_packet_count >= config.max_queued_packets) {
            ++total_limit_drops;
            result.status = EnqueueStatus::DroppedQueueLimit;
            return result;
        }

        Flow* flow = find_flow(packet.flow);
        if (flow == nullptr) {
            if (config.max_flows != 0 && flows.size() >= config.max_flows) {
                ++total_limit_drops;
                result.status = EnqueueStatus::DroppedFlowLimit;
                return result;
            }
            flow = create_flow(packet.flow);
        }
        result.flow_id = flow->id;

        const RateBytesPerSecond rate_bps = effective_rate(*flow);
        const Nanoseconds serialization =
            pacing_duration_ns(packet.size_bytes, rate_bps);

        Nanoseconds edt;
        Nanoseconds next_cursor;
        if (packet.tstamp_ns > 0) {
            // Caller-supplied EDT hint (external pacer / kernel-style tstamp).
            edt = std::max(packet.tstamp_ns, now_ns);
            next_cursor = std::max(flow->edt_cursor_ns, edt);
        } else {
            // Rate-derived legal departure: serialize after the flow's EDT
            // chain cursor, never earlier than the current clock.
            edt = std::max(now_ns, flow->edt_cursor_ns);
            next_cursor = (edt > std::numeric_limits<Nanoseconds>::max() -
                                   serialization)
                              ? std::numeric_limits<Nanoseconds>::max()
                              : edt + serialization;
        }

        // Horizon window truncation: reject future "hallucinated" timestamps
        // that lie beyond now + horizon. The packet does not consume rate
        // chain position when rejected.
        const Nanoseconds lead = edt - now_ns; // edt >= now_ns by construction
        if (lead > config.horizon_ns) {
            ++flow->horizon_drops;
            ++total_horizon_drops;
            result.status = EnqueueStatus::DroppedHorizon;
            result.horizon_drops_total = total_horizon_drops;
            return result;
        }

        PacketId packet_id = packet.id;
        if (packet_id == 0) {
            packet_id = next_packet_id++;
        } else if (packet_id >= next_packet_id) {
            next_packet_id = packet_id + 1;
        }

        const bool was_idle = flow->packets.empty() &&
                              flow->placement == Placement::Idle;

        Packet stored = packet;
        stored.id = packet_id;
        flow->packets.push_back(QueuedPacket{stored, edt});
        flow->edt_cursor_ns = next_cursor;

        ++flow->packets_enqueued;
        flow->bytes_enqueued += packet.size_bytes;
        ++total_packets_enqueued;
        total_bytes_enqueued += packet.size_bytes;
        ++queued_packet_count;
        queued_byte_count += packet.size_bytes;

        result.status = EnqueueStatus::Accepted;
        result.packet_id = packet_id;
        result.edt_ns = edt;
        result.horizon_drops_total = total_horizon_drops;

        if (was_idle) {
            activate_flow(*flow, edt, now_ns);
        }
        return result;
    }

    std::optional<DequeuedPacket> dequeue_packet(Nanoseconds now) {
        if (now > now_ns) {
            now_ns = now;
        }
        release_due(now_ns);

        // Selection loop. Every non-returning iteration performs a finite state
        // transition (throttle park or DRR rotation). The bound below is a
        // sound termination guard: a flow can be re-granted at most
        // max_packet_bytes times while accumulating >= 1 deficit byte per
        // turn; rotations move it round the FIFO and throttle moves it out.
        const std::size_t active_flows = new_flows.size() + old_flows.size();
        const std::size_t max_iterations =
            active_flows * (static_cast<std::size_t>(config.max_packet_bytes) + 8) + 64;

        for (std::size_t iteration = 0; iteration < max_iterations; ++iteration) {
            Flow* flow = pick_front_flow();
            if (flow == nullptr) {
                return std::nullopt; // No packet legal at this timestamp.
            }

            if (!flow->turn_open) {
                flow->deficit_bytes += turn_quantum(*flow);
                flow->turn_open = true;
            }

            QueuedPacket& head = flow->packets.front();

            if (head.edt_ns > now_ns) {
                // Defensive: an active front whose EDT is still future.
                throttle_front_flow(*flow, head.edt_ns);
                continue;
            }

            if (static_cast<ByteCount>(head.packet.size_bytes) > flow->deficit_bytes) {
                // This turn's byte budget cannot cover the head packet: close
                // the turn, carry the deficit and rotate/promote the flow.
                flow->turn_open = false;
                rotate_blocked_flow(*flow);
                continue;
            }

            // Transmit the head packet.
            QueuedPacket outgoing = std::move(flow->packets.front());
            flow->packets.pop_front();
            const std::uint32_t size = outgoing.packet.size_bytes;
            flow->deficit_bytes -= size;

            ++flow->packets_sent;
            flow->bytes_sent += size;
            ++total_packets_sent;
            total_bytes_sent += size;
            --queued_packet_count;
            queued_byte_count -= size;

            DequeuedPacket result;
            result.packet_id = outgoing.packet.id;
            result.flow_id = flow->id;
            result.flow = flow->key;
            result.size_bytes = size;
            result.edt_ns = outgoing.edt_ns;
            result.dequeue_ns = now_ns;

            if (flow->packets.empty()) {
                // Flow drained: leave the scheduling queues, keep the record
                // (rate config + stats) for future packets.
                remove_active_front(*flow);
                flow->placement = Placement::Idle;
                flow->turn_open = false;
            } else if (flow->packets.front().edt_ns > now_ns) {
                // Next packet is pacing-blocked: park the whole flow in the
                // throttle heap keyed by the new head EDT.
                throttle_front_flow(*flow, flow->packets.front().edt_ns);
            }
            // Otherwise the flow stays at the queue front with an open turn
            // and its carried deficit; the next dequeue continues the turn.

            return result;
        }

        // Unreachable for valid configuration; never return a packet we did
        // not account for.
        return std::nullopt;
    }

    SchedulerStats snapshot() const {
        SchedulerStats stats;
        stats.now_ns = now_ns;
        stats.flow_count = flows.size();
        stats.new_flow_count = new_flows.size();
        stats.old_flow_count = old_flows.size();
        stats.throttled_flow_count = throttled.size();
        stats.queued_packets = queued_packet_count;
        stats.queued_bytes = queued_byte_count;
        stats.packets_enqueued = total_packets_enqueued;
        stats.bytes_enqueued = total_bytes_enqueued;
        stats.packets_sent = total_packets_sent;
        stats.bytes_sent = total_bytes_sent;
        stats.horizon_drops = total_horizon_drops;
        stats.invalid_drops = total_invalid_drops;
        stats.limit_drops = total_limit_drops;
        stats.throttle_releases = total_throttle_releases;
        stats.rr_rotations = total_rr_rotations;
        return stats;
    }

    FlowStats flow_snapshot(const Flow& flow) const {
        FlowStats stats;
        stats.id = flow.id;
        stats.key = flow.key;
        stats.established = flow.established;
        stats.throttled = flow.placement == Placement::Throttled;
        stats.queued_packets = flow.packets.size();
        stats.queued_bytes = 0;
        for (const QueuedPacket& queued : flow.packets) {
            stats.queued_bytes += queued.packet.size_bytes;
        }
        stats.packets_enqueued = flow.packets_enqueued;
        stats.bytes_enqueued = flow.bytes_enqueued;
        stats.packets_sent = flow.packets_sent;
        stats.bytes_sent = flow.bytes_sent;
        stats.deficit_bytes = flow.deficit_bytes;
        stats.local_rate_bps = flow.local_rate_bps;
        stats.effective_rate_bps = effective_rate(flow);
        stats.horizon_drops = flow.horizon_drops;
        return stats;
    }

    void reset_state() {
        now_ns = 0;
        next_flow_id = 1;
        next_packet_id = 1;
        const std::size_t bucket_count = round_up_power_of_two(config.hash_bucket_count);
        buckets.clear();
        buckets.assign(bucket_count, {});
        bucket_mask = bucket_count - 1;
        flows.clear();
        new_flows.clear();
        old_flows.clear();
        throttled = {};
        total_packets_enqueued = 0;
        total_bytes_enqueued = 0;
        total_packets_sent = 0;
        total_bytes_sent = 0;
        total_horizon_drops = 0;
        total_invalid_drops = 0;
        total_limit_drops = 0;
        total_throttle_releases = 0;
        total_rr_rotations = 0;
        queued_packet_count = 0;
        queued_byte_count = 0;
    }
};

FqScheduler::FqScheduler(Config config)
    : config_(std::move(config)), impl_(std::make_unique<Impl>(config_)) {}

FqScheduler::~FqScheduler() = default;

FqScheduler::FqScheduler(FqScheduler&&) noexcept = default;

FqScheduler& FqScheduler::operator=(FqScheduler&&) noexcept = default;

const Config& FqScheduler::config() const noexcept {
    return config_;
}

Nanoseconds FqScheduler::now_ns() const noexcept {
    return impl_->now_ns;
}

void FqScheduler::advance_to(Nanoseconds now_ns) {
    if (now_ns > impl_->now_ns) {
        impl_->now_ns = now_ns;
    }
}

EnqueueResult FqScheduler::enqueue(const Packet& packet) {
    return impl_->enqueue_packet(packet);
}

EnqueueResult FqScheduler::enqueue_at(const Packet& packet, Nanoseconds now_ns) {
    advance_to(now_ns);
    return impl_->enqueue_packet(packet);
}

void FqScheduler::set_flow_rate(const FlowKey& flow_key,
                                RateBytesPerSecond bytes_per_second) {
    Flow* flow = impl_->find_flow(flow_key);
    if (flow == nullptr) {
        if (impl_->config.max_flows == 0 ||
            impl_->flows.size() < impl_->config.max_flows) {
            flow = impl_->create_flow(flow_key);
        } else {
            return;
        }
    }
    flow->local_rate_bps = bytes_per_second;
}

RateBytesPerSecond FqScheduler::flow_rate(const FlowKey& flow_key) const {
    const Flow* flow = impl_->find_flow(flow_key);
    return flow == nullptr ? 0 : flow->local_rate_bps;
}

void FqScheduler::promote_flow(const FlowKey& flow_key) {
    Flow* flow = impl_->find_flow(flow_key);
    if (flow == nullptr) {
        if (impl_->config.max_flows == 0 ||
            impl_->flows.size() < impl_->config.max_flows) {
            flow = impl_->create_flow(flow_key);
        } else {
            return;
        }
    }
    if (flow->established) {
        return;
    }
    if (flow->placement == Placement::NewQueue) {
        // Move the live queue linkage from the new FIFO to the old FIFO.
        // The flow may sit anywhere in the FIFO, so erase its id directly.
        auto& new_queue = impl_->new_flows;
        for (auto it = new_queue.begin(); it != new_queue.end(); ++it) {
            if (*it == flow->id) {
                new_queue.erase(it);
                break;
            }
        }
        flow->established = true;
        flow->placement = Placement::OldQueue;
        flow->turn_open = false;
        impl_->old_flows.push_back(flow->id);
    } else {
        flow->established = true;
        // Idle or throttled: activation/release will route to the old tier.
    }
}

std::size_t FqScheduler::release_due(Nanoseconds now_ns) {
    return impl_->release_due(now_ns);
}

std::optional<DequeuedPacket> FqScheduler::dequeue(Nanoseconds now_ns) {
    return impl_->dequeue_packet(now_ns);
}

std::vector<DequeuedPacket> FqScheduler::drain(Nanoseconds now_ns,
                                               std::size_t max_packets) {
    std::vector<DequeuedPacket> delivered;
    for (;;) {
        if (max_packets != 0 && delivered.size() >= max_packets) {
            break;
        }
        std::optional<DequeuedPacket> packet = dequeue(now_ns);
        if (!packet.has_value()) {
            break;
        }
        delivered.push_back(std::move(*packet));
    }
    return delivered;
}

SchedulerStats FqScheduler::stats() const {
    return impl_->snapshot();
}

std::optional<FlowStats> FqScheduler::flow_stats(const FlowKey& flow_key) const {
    const Flow* flow = impl_->find_flow(flow_key);
    if (flow == nullptr) {
        return std::nullopt;
    }
    return impl_->flow_snapshot(*flow);
}

std::vector<FlowStats> FqScheduler::all_flow_stats() const {
    std::vector<FlowStats> result;
    result.reserve(impl_->flows.size());
    for (const auto& flow : impl_->flows) {
        result.push_back(impl_->flow_snapshot(*flow));
    }
    return result;
}

std::size_t FqScheduler::hash_bucket_count() const {
    return impl_->buckets.size();
}

std::vector<std::size_t> FqScheduler::hash_bucket_loads() const {
    std::vector<std::size_t> loads;
    loads.reserve(impl_->buckets.size());
    for (const auto& bucket : impl_->buckets) {
        loads.push_back(bucket.size());
    }
    return loads;
}

void FqScheduler::reset() {
    impl_->reset_state();
}

} // namespace tcfq
