// Top-level CAKE-style queuing discipline.
//
// Four Diffserv tins (Bulk / BestEffort / Video / Voice) each own an
// independent COBALT AQM and an 8-way DRR++ flow scheduler. Every tin also
// receives a per-window byte quota derived from a configurable weight.
//
// Scheduling rule:
//   * Tins are visited strictly from Voice down to Bulk. A tin is eligible
//     while it has backlog and remaining quota, so high priority traffic is
//     served first and may borrow idle capacity.
//   * When every backlogged tin has exhausted its quota, all quotas are
//     refilled together. This demotes an over-threshold high-priority tin
//     back into ordinary rotation, guaranteeing Bulk traffic a bounded share
//     instead of being starved indefinitely.
#ifndef CAKE_CAKE_HPP
#define CAKE_CAKE_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "cake/cobalt.hpp"
#include "cake/flow_scheduler.hpp"
#include "cake/types.hpp"

namespace cake {

class CakeQdisc {
public:
    struct Config {
        Cobalt::Config cobalt;
        FlowScheduler::Config scheduler;
        // Relative weights, summed to 1000 by default.
        std::array<std::uint32_t, kTinCount> weights{
            500,  // Bulk
            250,  // BestEffort
            150,  // Video
            100   // Voice
        };
        Time quota_window = 100 * kMillisecond;
        std::uint32_t window_bytes = 125'000; // ~10 Mbit/s per 100 ms
        std::uint64_t rng_seed = 0xC0BA17;
    };

    struct TinStats {
        std::uint64_t bytes_sent = 0;
        std::uint64_t packets_sent = 0;
        FlowScheduler::Stats scheduler;
    };

    struct TotalStats {
        std::array<TinStats, kTinCount> tins;
        std::uint64_t total_sent = 0;
        std::uint64_t total_dropped = 0;
        std::uint64_t total_marked = 0;
        std::uint64_t quota_refills = 0;
    };

    CakeQdisc() : CakeQdisc(Config()) {}

    explicit CakeQdisc(const Config& config) : config_(config) {
        for (std::size_t t = 0; t < static_cast<std::size_t>(kTinCount);
             ++t) {
            schedulers_[t] =
                FlowScheduler(config_.cobalt, config_.scheduler,
                              config_.rng_seed +
                                  static_cast<std::uint64_t>(t) * 7919ULL);
            quota_[t] = quota_for(t);
        }
    }

    // Enqueue using the DSCP field for Diffserv4 classification.
    FlowScheduler::EnqueueResult enqueue(Packet packet) {
        return schedulers_[tin_index(classify_tin(packet.dscp))]
            .enqueue(packet);
    }

    FlowScheduler::EnqueueResult enqueue(Packet packet, Tin tin) {
        return schedulers_[tin_index(tin)].enqueue(packet);
    }

    bool dequeue(Time now, Packet& out) {
        if (all_empty()) {
            return false;
        }

        for (;;) {
            for (std::size_t t = static_cast<std::size_t>(kTinCount); t-- > 0;) {
                if (schedulers_[t].empty() || quota_[t] <= 0) {
                    continue;
                }
                if (!schedulers_[t].dequeue(now, out)) {
                    continue;
                }
                quota_[t] -= static_cast<std::int64_t>(out.length);
                record_sent(t, out);
                return true;
            }
            // Every backlogged tin is capped: refill and rotate shares.
            refill_quotas();
        }
    }

    bool empty() const {
        for (const auto& scheduler : schedulers_) {
            if (!scheduler.empty()) {
                return false;
            }
        }
        return true;
    }

    std::uint64_t queued_packets() const {
        std::uint64_t total = 0;
        for (const auto& scheduler : schedulers_) {
            total += scheduler.stats().queue_packets;
        }
        return total;
    }

    std::int64_t remaining_quota(Tin tin) const {
        return quota_[tin_index(tin)];
    }

    void refill_quotas() {
        for (std::size_t t = 0; t < static_cast<std::size_t>(kTinCount);
             ++t) {
            // Negative overshoot is preserved, preventing quota hoarding.
            quota_[t] += quota_for(t);
        }
        ++total_stats_.quota_refills;
    }

    const TotalStats& stats() {
        for (std::size_t t = 0; t < static_cast<std::size_t>(kTinCount);
             ++t) {
            total_stats_.tins[t].scheduler = schedulers_[t].stats();
        }
        rebuild_counters();
        return total_stats_;
    }

    const FlowScheduler& scheduler(Tin tin) const {
        return schedulers_[tin_index(tin)];
    }

    FlowScheduler& mutable_scheduler(Tin tin) {
        return schedulers_[tin_index(tin)];
    }

    static std::size_t tin_index(Tin tin) noexcept {
        return static_cast<std::size_t>(tin);
    }

private:
    std::int64_t quota_for(std::size_t tin) const {
        std::uint64_t total_weight = 0;
        for (std::uint32_t weight : config_.weights) {
            total_weight += weight;
        }
        return static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(config_.window_bytes) *
             config_.weights[tin]) /
            total_weight);
    }

    void record_sent(std::size_t tin, const Packet& packet) {
        TinStats& ts = total_stats_.tins[tin];
        ts.bytes_sent += static_cast<std::uint64_t>(packet.length);
        ++ts.packets_sent;
        ++total_stats_.total_sent;
        if (packet.ce_marked) {
            ++total_stats_.total_marked;
        }
    }

    bool all_empty() const {
        for (const auto& scheduler : schedulers_) {
            if (!scheduler.empty()) {
                return false;
            }
        }
        return true;
    }

    void rebuild_counters() {
        std::uint64_t dropped = 0;
        std::uint64_t marked = 0;
        for (const auto& scheduler : schedulers_) {
            const auto& st = scheduler.stats();
            dropped += st.blue_drops + st.tail_drops + st.eviction_drops;
            marked += scheduler.cobalt().stats().ecn_marks;
        }
        total_stats_.total_dropped = dropped;
        total_stats_.total_marked = marked;
    }

    Config config_;
    std::array<FlowScheduler, kTinCount> schedulers_;
    std::array<std::int64_t, kTinCount> quota_{};
    TotalStats total_stats_;
};

} // namespace cake

#endif // CAKE_CAKE_HPP
