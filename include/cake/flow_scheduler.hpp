// Per-tin scheduler combining an 8-way set-associative flow hash table with
// the sparse-flow-boost DRR++ deficit round-robin discipline.
//
// Flow table:
//   1024 slots are split into 128 sets of 8 ways. A flow id hashes to one
//   set and may occupy any of its 8 ways. Empty ways are preferred; when a
//   set is full the shortest (then oldest) queued flow is evicted, which
//   spreads collisions far better than a plain modulo hash.
//
// DRR++:
//   Newly arriving and idle-recovering flows enter the NEW_FLOWS list and
//   immediately receive one quantum of service credit, letting DNS/SSH/SYN/
//   VoIP traffic cut through backlogged elephant flows. Once a new flow
//   exhausts its quantum while still backlogged it is demoted to OLD_FLOWS
//   and joins ordinary deficit round-robin rotation.
#ifndef CAKE_FLOW_SCHEDULER_HPP
#define CAKE_FLOW_SCHEDULER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

#include "cake/cobalt.hpp"
#include "cake/types.hpp"

namespace cake {

class FlowScheduler {
public:
    static constexpr int kSetCount = 128;
    static constexpr int kWays = 8;
    static constexpr int kSlotCount = kSetCount * kWays; // 1024
    static constexpr std::size_t kListEnd =
        static_cast<std::size_t>(-1);

    enum class EnqueueResult { Admitted, BlueDropped, TailDropped, Evicted };

    struct Config {
        std::uint32_t capacity_packets = 4096;
        std::uint32_t quantum_bytes = 1514;
    };

    struct Stats {
        std::uint64_t admitted = 0;
        std::uint64_t blue_drops = 0;
        std::uint64_t tail_drops = 0;
        std::uint64_t eviction_drops = 0;
        std::uint64_t evictions = 0;
        std::uint32_t active_flows = 0;
        std::uint32_t queue_packets = 0;
    };

    FlowScheduler() : cobalt_(Cobalt::Config{}, 1) { reset_slot_links(); }

    FlowScheduler(const Cobalt::Config& cobalt_config, const Config& config,
                  std::uint64_t seed)
        : config_(config), cobalt_(cobalt_config, seed) {
        reset_slot_links();
    }

    void seed(std::uint64_t value) {
        cobalt_ = Cobalt(Cobalt::Config{}, value);
    }

    static int set_for_flow(std::uint64_t flow_id) noexcept {
        return static_cast<int>(mix_hash(flow_id) %
                                static_cast<std::uint64_t>(kSetCount));
    }

    EnqueueResult enqueue(Packet packet) {
        // BLUE first: unresponsive floods lose packets probabilistically even
        // before the hard capacity limit is reached.
        if (cobalt_.blue_enqueue_drop()) {
            ++stats_.blue_drops;
            return EnqueueResult::BlueDropped;
        }

        // Hard capacity applies per packet, regardless of whether its flow is
        // already installed; otherwise a single flood flow could grow without
        // limit and never trigger the BLUE overflow response.
        if (stats_.queue_packets >= config_.capacity_packets) {
            if (cobalt_.enqueue_tail_drop()) {
                ++stats_.tail_drops;
            }
            return EnqueueResult::TailDropped;
        }

        std::size_t slot = find_flow(packet.flow_id);
        if (slot == kListEnd) {
            slot = acquire_slot(packet.flow_id);
        }

        FlowSlot& fs = slots_[slot];
        fs.queue.push_back(packet);
        fs.packets = static_cast<std::uint32_t>(fs.queue.size());
        ++stats_.queue_packets;
        ++stats_.admitted;
        cobalt_.packet_enqueued();

        if (!fs.linked) {
            // A brand new flow or one recovering from idle gets the sparse
            // boost: one quantum and the head of NEW_FLOWS.
            fs.deficit = static_cast<std::int64_t>(config_.quantum_bytes);
            fs.credited = true;
            fs.in_new = true;
            list_push_new(slot);
            ++stats_.active_flows;
        }
        return EnqueueResult::Admitted;
    }

    // Transmits the next packet into `out`, silently skipping any AQM drops.
    // Returns false only when the tin is empty.
    bool dequeue(Time now, Packet& out) {
        for (;;) {
            std::size_t slot =
                new_head_ != kListEnd ? new_head_ : old_head_;
            if (slot == kListEnd) {
                cobalt_.idle_decay();
                cobalt_.notify_empty();
                return false;
            }

            FlowSlot& fs = slots_[slot];
            if (!fs.in_new && !fs.credited) {
                fs.deficit += static_cast<std::int64_t>(config_.quantum_bytes);
                fs.credited = true;
            }

            Packet& head = fs.queue.front();
            const Cobalt::Verdict verdict =
                cobalt_.dequeue_verdict(now, head.sojourn(now),
                                        head.ecn_capable);
            if (verdict == Cobalt::Verdict::Mark) {
                head.ce_marked = true;
            }
            if (verdict == Cobalt::Verdict::Drop) {
                remove_head_packet(slot);
                continue;
            }

            out = head;
            remove_head_packet(slot);
            slots_[slot].deficit -=
                static_cast<std::int64_t>(out.length);
            post_service(slot);
            return true;
        }
    }

    bool empty() const noexcept { return stats_.queue_packets == 0; }
    const Stats& stats() const noexcept { return stats_; }
    const Cobalt& cobalt() const noexcept { return cobalt_; }
    Cobalt& mutable_cobalt() noexcept { return cobalt_; }

    std::size_t find_flow(std::uint64_t flow_id) const noexcept {
        const int set = set_for_flow(flow_id);
        for (int way = 0; way < kWays; ++way) {
            const std::size_t slot =
                static_cast<std::size_t>(set * kWays + way);
            if (slots_[slot].active &&
                slots_[slot].flow_id == flow_id) {
                return slot;
            }
        }
        return kListEnd;
    }

    int active_flow_count() const noexcept {
        return static_cast<int>(stats_.active_flows);
    }

private:
    struct FlowSlot {
        std::uint64_t flow_id = 0;
        std::deque<Packet> queue;
        std::uint32_t packets = 0;
        std::int64_t deficit = 0;
        std::uint64_t last_used_seq = 0;
        std::size_t next = kListEnd;
        std::size_t prev = kListEnd;
        bool active = false;
        bool linked = false;
        bool in_new = false;
        bool credited = false;
    };

    void reset_slot_links() {
        for (std::size_t i = 0;
             i < static_cast<std::size_t>(kSlotCount); ++i) {
            slots_[i].next = kListEnd;
            slots_[i].prev = kListEnd;
        }
    }

    std::size_t acquire_slot(std::uint64_t flow_id) {
        const int set = set_for_flow(flow_id);
        for (int way = 0; way < kWays; ++way) {
            const std::size_t slot =
                static_cast<std::size_t>(set * kWays + way);
            if (!slots_[slot].active) {
                init_slot(slot, flow_id);
                return slot;
            }
        }
        return evict_within_set(set, flow_id);
    }

    std::size_t evict_within_set(int set, std::uint64_t new_flow_id) {
        std::size_t victim = static_cast<std::size_t>(set * kWays);
        for (int way = 1; way < kWays; ++way) {
            const std::size_t slot =
                static_cast<std::size_t>(set * kWays + way);
            const FlowSlot& best = slots_[victim];
            const FlowSlot& candidate = slots_[slot];
            // Shortest queue wins eviction; ties resolve to the oldest flow.
            if (candidate.packets < best.packets ||
                (candidate.packets == best.packets &&
                 candidate.last_used_seq < best.last_used_seq)) {
                victim = slot;
            }
        }

        stats_.eviction_drops += slots_[victim].packets;
        stats_.queue_packets =
            stats_.queue_packets >= slots_[victim].packets
                ? stats_.queue_packets - slots_[victim].packets
                : 0;
        detach(victim);
        --stats_.active_flows;
        ++stats_.evictions;
        init_slot(victim, new_flow_id);
        return victim;
    }

    void init_slot(std::size_t slot, std::uint64_t flow_id) {
        FlowSlot& s = slots_[slot];
        s.flow_id = flow_id;
        s.queue.clear();
        s.packets = 0;
        s.deficit = 0;
        s.last_used_seq = eviction_epoch_++;
        s.active = true;
        s.linked = false;
        s.in_new = false;
        s.credited = false;
        s.next = kListEnd;
        s.prev = kListEnd;
    }

    void remove_head_packet(std::size_t slot) {
        FlowSlot& s = slots_[slot];
        s.queue.pop_front();
        s.packets = static_cast<std::uint32_t>(s.queue.size());
        if (stats_.queue_packets > 0) {
            --stats_.queue_packets;
        }
        if (s.queue.empty()) {
            detach(slot);
            s.active = false;
            --stats_.active_flows;
        }
    }

    void post_service(std::size_t slot) {
        FlowSlot& s = slots_[slot];
        if (!s.active || s.queue.empty()) {
            return;
        }
        if (s.deficit < static_cast<std::int64_t>(s.queue.front().length)) {
            if (s.in_new) {
                // Quantum exhausted while backlogged: demote to OLD_FLOWS.
                list_remove(slot);
                s.in_new = false;
                list_push_old(slot);
            } else {
                list_rotate_old(slot);
            }
            s.credited = false;
        }
    }

    // Intrusive doubly linked list helpers.
    void list_push_new(std::size_t slot) {
        FlowSlot& s = slots_[slot];
        s.linked = true;
        s.prev = kListEnd;
        s.next = new_head_;
        if (new_head_ != kListEnd) {
            slots_[new_head_].prev = slot;
        }
        new_head_ = slot;
        if (new_tail_ == kListEnd) {
            new_tail_ = slot;
        }
    }

    void list_push_old(std::size_t slot) {
        FlowSlot& s = slots_[slot];
        s.linked = true;
        s.next = kListEnd;
        s.prev = old_tail_;
        if (old_tail_ != kListEnd) {
            slots_[old_tail_].next = slot;
        }
        old_tail_ = slot;
        if (old_head_ == kListEnd) {
            old_head_ = slot;
        }
    }

    void list_remove(std::size_t slot) {
        FlowSlot& s = slots_[slot];
        if (s.prev != kListEnd) {
            slots_[s.prev].next = s.next;
        } else if (new_head_ == slot) {
            new_head_ = s.next;
        } else if (old_head_ == slot) {
            old_head_ = s.next;
        }

        if (s.next != kListEnd) {
            slots_[s.next].prev = s.prev;
        } else if (new_tail_ == slot) {
            new_tail_ = s.prev;
        } else if (old_tail_ == slot) {
            old_tail_ = s.prev;
        }

        s.next = kListEnd;
        s.prev = kListEnd;
        s.linked = false;
    }

    void list_rotate_old(std::size_t slot) {
        if (old_head_ == slot && old_tail_ == slot) {
            return;
        }
        list_remove(slot);
        list_push_old(slot);
    }

    void detach(std::size_t slot) {
        if (slots_[slot].linked) {
            list_remove(slot);
        }
    }

    Config config_;
    Cobalt cobalt_;
    std::array<FlowSlot, kSlotCount> slots_{};
    Stats stats_;

    std::size_t new_head_ = kListEnd;
    std::size_t new_tail_ = kListEnd;
    std::size_t old_head_ = kListEnd;
    std::size_t old_tail_ = kListEnd;
    std::uint64_t eviction_epoch_ = 0;
};

} // namespace cake

#endif // CAKE_FLOW_SCHEDULER_HPP
