#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace kyber {

using Latency = std::chrono::nanoseconds;

struct LatencySnapshot {
    std::uint64_t samples{0U};
    std::uint64_t epochs_seen{0U};
    std::size_t epochs_retained{0U};
    Latency minimum{0};
    Latency p50{0};
    Latency p90{0};
    Latency p99{0};
    Latency p999{0};
    Latency maximum{0};
    Latency bucket_width{0};
};

// A fixed-bucket histogram whose newest epoch is the current write epoch.  The
// epoch ring gives an exact, cheap sliding view: advancing an epoch clears only
// the oldest slot, and percentile queries aggregate every retained slot.
class SlidingEpochLatencyEstimator {
public:
    struct Config {
        std::size_t bucket_count{8192U};
        Latency bucket_width{std::chrono::microseconds(1)};
        std::size_t epoch_samples{256U};
        std::size_t window_epochs{8U};
        bool auto_advance{true};
    };

    using Configuration = Config;

    SlidingEpochLatencyEstimator()
        : SlidingEpochLatencyEstimator(Config{})
    {
    }

    explicit SlidingEpochLatencyEstimator(Config config)
        : config_(normalize_config(config))
        , bucket_width_ns_(static_cast<std::uint64_t>(config_.bucket_width.count()))
        , epochs_(config_.window_epochs)
    {
        for (auto& epoch : epochs_) {
            epoch.buckets.assign(config_.bucket_count, 0U);
        }
    }

    void record(Latency latency) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (config_.auto_advance && active_samples_ >= config_.epoch_samples) {
            advance_locked();
        }
        insert_locked(latency);
    }

    template <typename Rep, typename Period>
    void record(std::chrono::duration<Rep, Period> latency) noexcept
    {
        record(std::chrono::duration_cast<Latency>(latency));
    }

    void record_sample(Latency latency) noexcept
    {
        record(latency);
    }

    void add_sample(Latency latency) noexcept
    {
        record(latency);
    }

    void advance_epoch() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        advance_locked();
    }

    void AdvanceEpoch() noexcept
    {
        advance_epoch();
    }

    void reset() noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& epoch : epochs_) {
            std::fill(epoch.buckets.begin(), epoch.buckets.end(), 0U);
            epoch.total = 0U;
            epoch.maximum_ns = 0U;
        }
        active_slot_ = 0U;
        active_samples_ = 0U;
        epochs_seen_ = 0U;
    }

    [[nodiscard]] Latency percentile(double quantile) const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return percentile_locked(quantile);
    }

    [[nodiscard]] Latency p99() const noexcept
    {
        return percentile(0.99);
    }

    [[nodiscard]] Latency P99() const noexcept
    {
        return p99();
    }

    [[nodiscard]] Latency Percentile(double quantile) const noexcept
    {
        return percentile(quantile);
    }

    [[nodiscard]] Latency p999() const noexcept
    {
        return percentile(0.999);
    }

    [[nodiscard]] LatencySnapshot snapshot() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return snapshot_locked();
    }

    [[nodiscard]] std::uint64_t sample_count() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t total = 0U;
        for (const auto& epoch : epochs_) {
            total += epoch.total;
        }
        return total;
    }

    [[nodiscard]] std::uint64_t current_epoch_samples() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_samples_;
    }

    [[nodiscard]] std::uint64_t epoch() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return epochs_seen_;
    }

    [[nodiscard]] Config config() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_;
    }

    void set_auto_advance(bool enabled) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_.auto_advance = enabled;
    }

private:
    struct Epoch {
        std::vector<std::uint64_t> buckets;
        std::uint64_t total{0U};
        std::uint64_t maximum_ns{0U};
    };

    static Config normalize_config(Config config) noexcept
    {
        config.bucket_count = std::max<std::size_t>(config.bucket_count, 2U);
        if (config.bucket_width <= Latency::zero()) {
            config.bucket_width = Latency(1);
        }
        config.epoch_samples = std::max<std::size_t>(config.epoch_samples, 1U);
        config.window_epochs = std::max<std::size_t>(config.window_epochs, 1U);
        return config;
    }

    [[nodiscard]] static std::uint64_t nonnegative_count(Latency latency) noexcept
    {
        if (latency <= Latency::zero()) {
            return 0U;
        }
        return static_cast<std::uint64_t>(latency.count());
    }

    void insert_locked(Latency latency) noexcept
    {
        const std::uint64_t value_ns = nonnegative_count(latency);
        const std::uint64_t bucket_span = bucket_width_ns_;
        const std::uint64_t last_bucket = static_cast<std::uint64_t>(config_.bucket_count - 1U);
        const std::uint64_t bucket =
            std::min(value_ns / bucket_span, last_bucket);

        Epoch& epoch = epochs_[active_slot_];
        ++epoch.buckets[static_cast<std::size_t>(bucket)];
        ++epoch.total;
        epoch.maximum_ns = std::max(epoch.maximum_ns, value_ns);
        ++active_samples_;
    }

    void advance_locked() noexcept
    {
        active_slot_ = (active_slot_ + 1U) % epochs_.size();
        Epoch& epoch = epochs_[active_slot_];
        std::fill(epoch.buckets.begin(), epoch.buckets.end(), 0U);
        epoch.total = 0U;
        epoch.maximum_ns = 0U;
        active_samples_ = 0U;
        ++epochs_seen_;
    }

    [[nodiscard]] Latency percentile_locked(double quantile) const noexcept
    {
        std::uint64_t total = 0U;
        std::uint64_t maximum_ns = 0U;
        for (const auto& epoch : epochs_) {
            total += epoch.total;
            maximum_ns = std::max(maximum_ns, epoch.maximum_ns);
        }
        if (total == 0U) {
            return Latency::zero();
        }

        const double bounded = std::min(1.0, std::max(0.0, quantile));
        const double total_as_double = static_cast<double>(total);
        std::uint64_t rank = static_cast<std::uint64_t>(
            std::ceil(bounded * total_as_double));
        rank = std::max<std::uint64_t>(rank, 1U);
        rank = std::min(rank, total);

        std::uint64_t cumulative = 0U;
        std::size_t selected = 0U;
        bool found = false;
        for (std::size_t bucket = 0U; bucket < config_.bucket_count; ++bucket) {
            std::uint64_t count = 0U;
            for (const auto& epoch : epochs_) {
                count += epoch.buckets[bucket];
            }
            cumulative += count;
            if (cumulative >= rank) {
                selected = bucket;
                found = true;
                break;
            }
        }
        if (!found) {
            selected = config_.bucket_count - 1U;
        }

        if (selected == config_.bucket_count - 1U && maximum_ns > 0U) {
            return Latency(static_cast<Latency::rep>(maximum_ns));
        }
        const std::uint64_t lower_ns =
            static_cast<std::uint64_t>(selected) * bucket_width_ns_;
        return Latency(static_cast<Latency::rep>(lower_ns));
    }

    [[nodiscard]] LatencySnapshot snapshot_locked() const noexcept
    {
        LatencySnapshot result;
        result.samples = 0U;
        result.epochs_seen = epochs_seen_;
        result.epochs_retained = epochs_.size();
        result.minimum = Latency::zero();
        result.maximum = Latency::zero();
        result.bucket_width = config_.bucket_width;

        std::uint64_t total = 0U;
        std::uint64_t maximum_ns = 0U;
        std::uint64_t minimum_ns = 0U;
        bool minimum_found = false;
        for (const auto& epoch : epochs_) {
            total += epoch.total;
            maximum_ns = std::max(maximum_ns, epoch.maximum_ns);
            if (epoch.total > 0U) {
                for (std::size_t bucket = 0U; bucket < epoch.buckets.size(); ++bucket) {
                    if (epoch.buckets[bucket] > 0U) {
                        const std::uint64_t candidate_ns =
                            static_cast<std::uint64_t>(bucket) * bucket_width_ns_;
                        if (!minimum_found || candidate_ns < minimum_ns) {
                            minimum_ns = candidate_ns;
                            minimum_found = true;
                        }
                        break;
                    }
                }
            }
        }
        result.samples = total;

        if (total > 0U) {
            result.minimum = Latency(static_cast<Latency::rep>(minimum_ns));
            result.maximum = Latency(static_cast<Latency::rep>(maximum_ns));
            result.p50 = percentile_locked(0.50);
            result.p90 = percentile_locked(0.90);
            result.p99 = percentile_locked(0.99);
            result.p999 = percentile_locked(0.999);
        }
        return result;
    }

    Config config_;
    std::uint64_t bucket_width_ns_;
    std::vector<Epoch> epochs_;
    std::size_t active_slot_{0U};
    std::uint64_t active_samples_{0U};
    std::uint64_t epochs_seen_{0U};
    mutable std::mutex mutex_;
};

using LatencyHistogram = SlidingEpochLatencyEstimator;
using Histogram = SlidingEpochLatencyEstimator;
using P99Estimator = SlidingEpochLatencyEstimator;
using EpochLatencyEstimator = SlidingEpochLatencyEstimator;

} // namespace kyber
