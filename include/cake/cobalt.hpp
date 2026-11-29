// COBALT: the hybrid AQM used inside every CAKE tin.
//
// Two cooperating engines drive congestion control:
//   * CoDel  - measures head-packet sojourn time. Once sojourn stays at or
//              above `target` for longer than `interval`, the engine enters a
//              dropping/marking state whose inter-drop schedule follows the
//              control law `interval / sqrt(count)`. ECN capable packets are
//              CE marked in preference to being dropped. When the queue
//              recovers the engine backs off smoothly (count is decremented,
//              never reset to zero) so subsequent episodes ramp up faster.
//   * BLUE   - maintains a fixed-point drop probability `p_drop`. The
//              probability steps up when the queue overflows and decays very
//              slowly while the queue drains, directly punishing unresponsive
//              floods that ignore ECN/loss feedback. If ECN marking fails to
//              relieve the queue, marking is latched off and the flow is force
//              dropped so it can never accumulate behind CE marks forever.
#ifndef CAKE_COBALT_HPP
#define CAKE_COBALT_HPP

#include <cmath>
#include <cstdint>

#include "cake/types.hpp"

namespace cake {

class Cobalt {
public:
    struct Config {
        Time target = 5 * kMillisecond;
        Time interval = 100 * kMillisecond;
        std::uint32_t capacity_packets = 1024;
        // Consecutive in-state marking episodes tolerated before ECN is
        // treated as ineffective and force-drops take over.
        std::uint32_t ecn_fallback_threshold = 8;
    };

    struct Stats {
        std::uint64_t packets = 0;
        std::uint64_t codel_drops = 0;
        std::uint64_t ecn_marks = 0;
        std::uint64_t blue_drops = 0;
        std::uint64_t tail_drops = 0;
        std::uint32_t queue_length = 0;
    };

    Cobalt() : Cobalt(Config(), 1) {}
    explicit Cobalt(std::uint64_t seed) : Cobalt(Config(), seed) {}
    Cobalt(const Config& config, std::uint64_t seed = 1)
        : config_(config), rng_(seed) {}

    // BLUE probability is stored as Q16 fixed point over 2^16.
    static constexpr std::uint32_t kBlueScale = 0x10000; // 65536 == 1.0
    static constexpr std::uint32_t kBlueFloor = 4;
    static constexpr std::uint32_t kBlueCeil = kBlueScale;
    static constexpr std::uint32_t kBlueStep = 256;
    static constexpr std::uint32_t kBlueDecay = 1;

    // Decision returned for the head packet on each dequeue attempt.
    enum class Verdict { Pass, Drop, Mark };

    // Probabilistic BLUE drop evaluated while enqueueing. Unresponsive floods
    // therefore lose packets before the queue can grow without bound.
    bool blue_enqueue_drop() noexcept {
        if (blue_p_drop_ <= rng_.next_u16()) {
            return false;
        }
        ++stats_.blue_drops;
        return true;
    }

    // Hard tail drop: BLUE steps its probability up toward the ceiling.
    bool enqueue_tail_drop() noexcept {
        if (stats_.queue_length < config_.capacity_packets) {
            return false;
        }
        ++stats_.tail_drops;
        blue_step_up();
        return true;
    }

    void packet_enqueued() noexcept {
        ++stats_.queue_length;
        ++stats_.packets;
    }

    // Slow BLUE decay, invoked whenever the tin had nothing to send.
    void idle_decay() noexcept {
        if (blue_p_drop_ > kBlueFloor) {
            blue_p_drop_ -= kBlueDecay;
        }
    }

    // Core CoDel evaluation for the head packet given its sojourn time.
    Verdict dequeue_verdict(Time now, Time sojourn, bool ecn_capable) noexcept {
        if (stats_.queue_length > 0) {
            --stats_.queue_length;
        }

        const bool above_target = sojourn >= config_.target;
        if (!above_target) {
            // Queue is healthy: leave the dropping state and back off the
            // control-law count smoothly instead of resetting it.
            first_above_time_ = 0;
            if (dropping_) {
                dropping_ = false;
                if (count_ > 0) {
                    --count_;
                }
            }
            // Once sojourn falls below target, congestion has clearly eased:
            // re-arm ECN for future episodes.
            ecn_fallen_back_ = false;
            consecutive_marks_ = 0;
            return Verdict::Pass;
        }

        if (first_above_time_ == 0) {
            first_above_time_ = now + config_.interval;
        } else if (now >= first_above_time_) {
            return congestion_action(now, ecn_capable);
        }
        return Verdict::Pass;
    }

    // Explicitly leave the dropping/marking state without consuming a packet.
    void notify_empty() noexcept {
        first_above_time_ = 0;
        dropping_ = false;
        if (count_ > 0) {
            --count_;
        }
    }

    void blue_step_up() noexcept {
        const std::uint32_t room = kBlueCeil - blue_p_drop_;
        blue_p_drop_ += room < kBlueStep ? room : kBlueStep;
    }

    // Test/inspection accessors.
    bool dropping() const noexcept { return dropping_; }
    std::uint32_t count() const noexcept { return count_; }
    std::uint32_t blue_p_drop() const noexcept { return blue_p_drop_; }
    bool ecn_fallen_back() const noexcept { return ecn_fallen_back_; }
    const Stats& stats() const noexcept { return stats_; }
    Stats& mutable_stats() noexcept { return stats_; }

    // Control law: next drop time = entry_time + interval / sqrt(count).
    Time control_law(Time t, std::uint32_t count) const noexcept {
        const double scaled =
            static_cast<double>(config_.interval) /
            std::sqrt(static_cast<double>(count == 0 ? 1 : count));
        return t + static_cast<Time>(scaled);
    }

private:
    Verdict congestion_action(Time now, bool ecn_capable) noexcept {
        if (!dropping_) {
            // Just crossed into a persistent congestion episode.
            dropping_ = true;
            drop_next_ = control_law(now, count_);
        }

        // Catch up if the scheduler could not service packets fast enough:
        // every overdue control-law interval increments the count.
        while (now >= drop_next_ && dropping_) {
            ++count_;
            drop_next_ = control_law(now, count_);
        }

        // Track marking effectiveness. A flood that keeps the queue pinned
        // above target despite CE marks trips the ECN fallback latch, after
        // which packets are force-dropped rather than re-marked forever.
        if (ecn_capable && !ecn_fallen_back_) {
            if (++consecutive_marks_ >= config_.ecn_fallback_threshold) {
                ecn_fallen_back_ = true;
            }
            ++stats_.ecn_marks;
            return Verdict::Mark;
        }

        ++stats_.codel_drops;
        return Verdict::Drop;
    }

    Config config_;
    Random rng_;
    Stats stats_;

    bool dropping_ = false;
    bool ecn_fallen_back_ = false;
    std::uint32_t count_ = 0;
    std::uint32_t consecutive_marks_ = 0;
    Time first_above_time_ = 0;
    Time drop_next_ = 0;
    std::uint32_t blue_p_drop_ = kBlueFloor;
};

} // namespace cake

#endif // CAKE_COBALT_HPP
