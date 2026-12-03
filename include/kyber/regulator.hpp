#pragma once

#include "kyber/domain.hpp"
#include "kyber/latency_histogram.hpp"
#include "kyber/token_pool.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace kyber {

enum class RegulationState : std::uint8_t {
    Great = 0,
    Good = 1,
    Bad = 2,
};

inline const char* regulation_state_name(RegulationState state) noexcept
{
    switch (state) {
    case RegulationState::Great:
        return "great";
    case RegulationState::Good:
        return "good";
    case RegulationState::Bad:
        return "bad";
    default:
        return "unknown";
    }
}

struct LatencyTargets {
    Latency read{std::chrono::microseconds(500)};
    Latency write{std::chrono::milliseconds(2)};
    Latency writeback{std::chrono::milliseconds(5)};

    [[nodiscard]] Latency target(Domain domain) const noexcept
    {
        switch (domain_index(domain)) {
        case 0U:
            return read;
        case 1U:
            return write;
        case 2U:
            return writeback;
        default:
            return read;
        }
    }
};

struct TokenRegulationConfig {
    LatencyTargets targets{};

    // A read p99 above target * bad_enter_ratio enters Bad immediately.
    // Recovery requires target * great_enter_ratio for great_streak_epochs
    // consecutive evaluations.
    double bad_enter_ratio{1.0};
    double great_enter_ratio{0.80};

    // Bad cuts by current / bad_step_divisor (at least one token).  Great
    // releases one bounded step per stable evaluation.
    int bad_step_divisor{2};
    int recovery_step_tokens{4};

    std::size_t bad_streak_epochs{1U};
    std::size_t great_streak_epochs{2U};
    std::size_t epoch_samples{256U};

    bool auto_evaluate{true};
    bool shrink_read_tokens{false};
    bool recover_read_tokens{true};
    bool recover_without_read_traffic{true};

    std::size_t histogram_epochs{8U};
    std::size_t histogram_buckets{8192U};
    Latency histogram_bucket_width{std::chrono::microseconds(1)};
};

struct RegulationSnapshot {
    std::uint64_t evaluations{0U};
    std::uint64_t bad_epochs{0U};
    std::uint64_t great_epochs{0U};
    std::array<RegulationState, kDomainCount> states{
        RegulationState::Good,
        RegulationState::Good,
        RegulationState::Good,
    };
    std::array<int, kDomainCount> limits{0, 0, 0};
    std::array<int, kDomainCount> reserves{0, 0, 0};
    std::array<int, kDomainCount> maxima{0, 0, 0};
    std::array<Latency, kDomainCount> p99{Latency::zero(), Latency::zero(),
                                         Latency::zero()};
    LatencyTargets targets{};
};

// A small Great/Good/Bad state machine over per-domain token limits.  The read
// domain is the priority signal: a read p99 breach cuts Write and Writeback in
// the same evaluation.  Stable read epochs release those limits in bounded
// steps.  A domain can never be cut below its pool reserve.
class AdaptiveTokenController {
public:
    using Config = TokenRegulationConfig;
    using Snapshot = RegulationSnapshot;

    explicit AdaptiveTokenController(MultiDomainTokenPool& pool)
        : AdaptiveTokenController(pool, TokenRegulationConfig{})
    {
    }

    AdaptiveTokenController(MultiDomainTokenPool& pool, TokenRegulationConfig config)
        : pool_(pool)
        , config_(normalize_config(config))
        , histograms_{
              SlidingEpochLatencyEstimator(make_histogram_config(config_)),
              SlidingEpochLatencyEstimator(make_histogram_config(config_)),
              SlidingEpochLatencyEstimator(make_histogram_config(config_)),
          }
        , states_{RegulationState::Good, RegulationState::Good,
                  RegulationState::Good}
    {
    }

    AdaptiveTokenController(const AdaptiveTokenController&) = delete;
    AdaptiveTokenController& operator=(const AdaptiveTokenController&) = delete;

    // Records one I/O completion.  When auto_evaluate is enabled, an evaluation
    // is run after a configurable number of samples from all domains.
    [[nodiscard]] bool record_latency(Domain domain, Latency latency) noexcept
    {
        if (!is_valid_domain(domain)) {
            return false;
        }
        const std::size_t index = domain_index(domain);
        std::lock_guard<std::mutex> lock(mutex_);
        histograms_[index].record(latency);
        ++samples_since_evaluation_[index];
        ++samples_since_evaluation_total_;

        bool evaluated = false;
        if (config_.auto_evaluate
            && samples_since_evaluation_total_ >= config_.epoch_samples) {
            evaluate_locked();
            evaluated = true;
        }
        return evaluated;
    }

    template <typename Rep, typename Period>
    [[nodiscard]] bool record_latency(
        Domain domain, std::chrono::duration<Rep, Period> latency) noexcept
    {
        return record_latency(domain, std::chrono::duration_cast<Latency>(latency));
    }

    [[nodiscard]] bool record_sample(Domain domain, Latency latency) noexcept
    {
        return record_latency(domain, latency);
    }

    [[nodiscard]] bool observe(Domain domain, Latency latency) noexcept
    {
        return record_latency(domain, latency);
    }

    [[nodiscard]] bool RecordLatency(Domain domain, Latency latency) noexcept
    {
        return record_latency(domain, latency);
    }

    // Evaluates the current sliding histogram window without moving its epoch.
    void evaluate_epoch() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        evaluate_locked();
    }

    // Rotates every domain histogram ring and then applies the step controller.
    void advance_epoch() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& histogram : histograms_) {
            histogram.advance_epoch();
        }
        evaluate_locked();
    }

    void on_epoch_end() noexcept
    {
        advance_epoch();
    }

    void tick() noexcept
    {
        evaluate_epoch();
    }

    void EvaluateEpoch() noexcept
    {
        evaluate_epoch();
    }

    [[nodiscard]] RegulationState state(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return RegulationState::Bad;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return states_[domain_index(domain)];
    }

    [[nodiscard]] RegulationState regulation_state(Domain domain) const noexcept
    {
        return state(domain);
    }

    [[nodiscard]] RegulationState State(Domain domain) const noexcept
    {
        return state(domain);
    }

    [[nodiscard]] Latency p99(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return Latency::zero();
        }
        return histograms_[domain_index(domain)].p99();
    }

    [[nodiscard]] LatencySnapshot latency_snapshot(Domain domain) const noexcept
    {
        if (!is_valid_domain(domain)) {
            return LatencySnapshot{};
        }
        return histograms_[domain_index(domain)].snapshot();
    }

    [[nodiscard]] LatencyTargets targets() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_.targets;
    }

    void set_target(Domain domain, Latency target) noexcept
    {
        if (!is_valid_domain(domain) || target <= Latency::zero()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        switch (domain_index(domain)) {
        case 0U:
            config_.targets.read = target;
            break;
        case 1U:
            config_.targets.write = target;
            break;
        case 2U:
            config_.targets.writeback = target;
            break;
        default:
            break;
        }
    }

    void set_read_target(Latency target) noexcept
    {
        set_target(Domain::Read, target);
    }

    void set_targets(LatencyTargets targets) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        targets.read = positive_target(targets.read);
        targets.write = positive_target(targets.write);
        targets.writeback = positive_target(targets.writeback);
        config_.targets = targets;
    }

    void set_auto_evaluate(bool enabled) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_.auto_evaluate = enabled;
    }

    [[nodiscard]] std::uint64_t epoch() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return evaluations_;
    }

    [[nodiscard]] RegulationSnapshot snapshot() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        RegulationSnapshot result;
        result.evaluations = evaluations_;
        result.bad_epochs = bad_epochs_;
        result.great_epochs = great_epochs_;
        result.targets = config_.targets;
        for (std::size_t index = 0U; index < kDomainCount; ++index) {
            result.states[index] = states_[index];
            result.limits[index] = pool_.limit(kAllDomains[index]);
            result.reserves[index] = pool_.reserve_min_tokens(kAllDomains[index]);
            result.maxima[index] = pool_.max_tokens(kAllDomains[index]);
            result.p99[index] = histograms_[index].p99();
        }
        return result;
    }

    [[nodiscard]] const TokenRegulationConfig& config() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_;
    }

private:
    static Latency positive_target(Latency value) noexcept
    {
        return value <= Latency::zero() ? Latency(1) : value;
    }

    static Config normalize_config(Config config) noexcept
    {
        config.targets.read = positive_target(config.targets.read);
        config.targets.write = positive_target(config.targets.write);
        config.targets.writeback = positive_target(config.targets.writeback);
        config.bad_enter_ratio = std::max(0.01, config.bad_enter_ratio);
        config.great_enter_ratio =
            std::min(config.bad_enter_ratio,
                     std::max(0.0, config.great_enter_ratio));
        config.bad_step_divisor = std::max(2, config.bad_step_divisor);
        config.recovery_step_tokens = std::max(1, config.recovery_step_tokens);
        config.bad_streak_epochs = std::max<std::size_t>(1U, config.bad_streak_epochs);
        config.great_streak_epochs =
            std::max<std::size_t>(1U, config.great_streak_epochs);
        config.epoch_samples = std::max<std::size_t>(1U, config.epoch_samples);
        config.histogram_epochs = std::max<std::size_t>(1U, config.histogram_epochs);
        config.histogram_buckets =
            std::max<std::size_t>(2U, config.histogram_buckets);
        if (config.histogram_bucket_width <= Latency::zero()) {
            config.histogram_bucket_width = Latency(1);
        }
        return config;
    }

    static SlidingEpochLatencyEstimator::Config make_histogram_config(
        const TokenRegulationConfig& config) noexcept
    {
        SlidingEpochLatencyEstimator::Config result;
        result.bucket_count = config.histogram_buckets;
        result.bucket_width = config.histogram_bucket_width;
        result.epoch_samples = config.epoch_samples;
        result.window_epochs = config.histogram_epochs;
        result.auto_advance = true;
        return result;
    }

    [[nodiscard]] bool read_breached(Latency p99_value, const LatencyTargets& targets) const noexcept
    {
        const double target_ns = static_cast<double>(targets.read.count());
        const double observed_ns = static_cast<double>(p99_value.count());
        return observed_ns > target_ns * config_.bad_enter_ratio;
    }

    [[nodiscard]] bool read_is_great(Latency p99_value, const LatencyTargets& targets) const noexcept
    {
        const double target_ns = static_cast<double>(targets.read.count());
        const double observed_ns = static_cast<double>(p99_value.count());
        return observed_ns <= target_ns * config_.great_enter_ratio;
    }

    [[nodiscard]] bool domain_breached(Domain domain, Latency p99_value,
                                       const LatencyTargets& targets) const noexcept
    {
        const double target_ns = static_cast<double>(targets.target(domain).count());
        const double observed_ns = static_cast<double>(p99_value.count());
        return observed_ns > target_ns * config_.bad_enter_ratio;
    }

    [[nodiscard]] bool domain_is_great(Domain domain, Latency p99_value,
                                      const LatencyTargets& targets) const noexcept
    {
        const double target_ns = static_cast<double>(targets.target(domain).count());
        const double observed_ns = static_cast<double>(p99_value.count());
        return observed_ns <= target_ns * config_.great_enter_ratio;
    }

    void shrink_locked(Domain domain) noexcept
    {
        const int current = pool_.limit(domain);
        const int reserve = pool_.reserve_min_tokens(domain);
        if (current <= reserve) {
            pool_.set_limit(domain, reserve);
            return;
        }
        const int step = std::max(1, current / config_.bad_step_divisor);
        const int candidate = std::max(reserve, current - step);
        pool_.set_limit(domain, candidate);
    }

    void recover_locked(Domain domain) noexcept
    {
        const int current = pool_.limit(domain);
        const int maximum = pool_.max_tokens(domain);
        if (current >= maximum) {
            return;
        }
        const int candidate = std::min(
            maximum, current + config_.recovery_step_tokens);
        pool_.set_limit(domain, candidate);
    }

    void evaluate_locked() noexcept
    {
        std::array<LatencySnapshot, kDomainCount> snapshots{};
        std::array<bool, kDomainCount> sampled{false, false, false};
        std::array<bool, kDomainCount> breached{false, false, false};
        std::array<bool, kDomainCount> great{false, false, false};

        for (std::size_t index = 0U; index < kDomainCount; ++index) {
            snapshots[index] = histograms_[index].snapshot();
            sampled[index] = samples_since_evaluation_[index] > 0U;
            if (sampled[index]) {
                breached[index] =
                    domain_breached(kAllDomains[index], snapshots[index].p99,
                                    config_.targets);
                great[index] =
                    domain_is_great(kAllDomains[index], snapshots[index].p99,
                                    config_.targets);
            } else {
                great[index] = config_.recover_without_read_traffic;
            }
        }

        const bool read_bad = sampled[0] && read_breached(snapshots[0].p99, config_.targets);
        const bool read_stable = !sampled[0]
            ? config_.recover_without_read_traffic
            : read_is_great(snapshots[0].p99, config_.targets);
        const bool low_domain_bad = breached[1] || breached[2];
        const bool low_domains_great =
            (!sampled[1] || great[1]) && (!sampled[2] || great[2]);

        ++evaluations_;

        if (read_bad) {
            ++bad_streak_;
            great_streak_ = 0U;
            if (bad_streak_ >= config_.bad_streak_epochs) {
                ++bad_epochs_;
                shrink_locked(Domain::Write);
                shrink_locked(Domain::Writeback);
                if (config_.shrink_read_tokens) {
                    shrink_locked(Domain::Read);
                }
                states_[domain_index(Domain::Read)] = RegulationState::Bad;
                states_[domain_index(Domain::Write)] = RegulationState::Bad;
                states_[domain_index(Domain::Writeback)] = RegulationState::Bad;
            }
        } else if (!read_stable || !low_domains_great) {
            bad_streak_ = 0U;
            great_streak_ = 0U;
            for (auto& state : states_) {
                state = RegulationState::Good;
            }
            if (low_domain_bad && sampled[1] && breached[1]) {
                shrink_locked(Domain::Write);
                states_[domain_index(Domain::Write)] = RegulationState::Bad;
            }
            if (low_domain_bad && sampled[2] && breached[2]) {
                shrink_locked(Domain::Writeback);
                states_[domain_index(Domain::Writeback)] = RegulationState::Bad;
            }
        } else {
            bad_streak_ = 0U;
            ++great_streak_;
            if (great_streak_ >= config_.great_streak_epochs) {
                ++great_epochs_;
                if (config_.recover_read_tokens) {
                    recover_locked(Domain::Read);
                }
                recover_locked(Domain::Write);
                recover_locked(Domain::Writeback);
                for (auto& state : states_) {
                    state = RegulationState::Great;
                }
            } else {
                for (auto& state : states_) {
                    state = RegulationState::Good;
                }
            }
        }

        for (auto& count : samples_since_evaluation_) {
            count = 0U;
        }
        samples_since_evaluation_total_ = 0U;
    }

    MultiDomainTokenPool& pool_;
    Config config_;
    std::array<SlidingEpochLatencyEstimator, kDomainCount> histograms_;
    std::array<RegulationState, kDomainCount> states_;
    std::array<std::size_t, kDomainCount> samples_since_evaluation_{0U, 0U, 0U};
    std::size_t samples_since_evaluation_total_{0U};
    std::uint64_t evaluations_{0U};
    std::uint64_t bad_streak_{0U};
    std::uint64_t great_streak_{0U};
    std::uint64_t bad_epochs_{0U};
    std::uint64_t great_epochs_{0U};
    mutable std::mutex mutex_;
};

using StepwiseTokenController = AdaptiveTokenController;
using LatencyTargetRegulator = AdaptiveTokenController;
using StepwiseRegulator = AdaptiveTokenController;

} // namespace kyber
