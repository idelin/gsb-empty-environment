// Brute-force reference used by the benchmark's speedup comparison.
//
// It keeps the retained samples in a flat insertion-ordered vector. Every
// query performs a full scan to slice the interval, copies the values and
// runs std::sort before computing the same linear-interpolation quantiles.
// This is the "slice and re-sort on every query" baseline from the task
// statement.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace gsb::bench {

struct NaiveStats {
    uint64_t count = 0;
    double sum = 0.0;
    double min = std::numeric_limits<double>::quiet_NaN();
    double max = std::numeric_limits<double>::quiet_NaN();
    double p50 = std::numeric_limits<double>::quiet_NaN();
    double p95 = std::numeric_limits<double>::quiet_NaN();
    double p99 = std::numeric_limits<double>::quiet_NaN();
};

class NaiveWindow {
public:
    struct Sample {
        int64_t ts;
        double value;
    };

    void insert(int64_t ts, double value) {
        if (value == 0.0) {
            value = +0.0;
        }
        samples_.push_back({ts, value});
    }

    void advance_watermark(int64_t watermark) {
        if (watermark <= watermark_) {
            return;
        }
        watermark_ = watermark;
        samples_.erase(
            std::remove_if(samples_.begin(), samples_.end(),
                           [watermark](const Sample& sample) {
                               return sample.ts <= watermark;
                           }),
            samples_.end());
    }

    uint64_t size() const noexcept { return static_cast<uint64_t>(samples_.size()); }

    // Full "slice + sort + statistics" query.
    NaiveStats query(int64_t from, int64_t to) const {
        NaiveStats stats;
        if (from > to) {
            return stats;
        }
        std::vector<double> values;
        values.reserve(64);
        double sum = 0.0;
        for (const Sample& sample : samples_) {
            if (sample.ts >= from && sample.ts <= to) {
                values.push_back(sample.value);
                sum += sample.value;
            }
        }
        stats.count = static_cast<uint64_t>(values.size());
        if (values.empty()) {
            return stats;
        }
        stats.sum = sum;
        std::sort(values.begin(), values.end());
        stats.min = values.front();
        stats.max = values.back();
        stats.p50 = percentile(values, 0.50);
        stats.p95 = percentile(values, 0.95);
        stats.p99 = percentile(values, 0.99);
        return stats;
    }

    // Extract only the interval values (no sorting); used for the
    // sort-kernel-only comparison.
    std::vector<double> extract(int64_t from, int64_t to) const {
        std::vector<double> values;
        for (const Sample& sample : samples_) {
            if (sample.ts >= from && sample.ts <= to) {
                values.push_back(sample.value);
            }
        }
        return values;
    }

    static double percentile(const std::vector<double>& sorted, double p) {
        const size_t n = sorted.size();
        if (n == 0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        if (p <= 0.0) {
            return sorted.front();
        }
        if (p >= 1.0) {
            return sorted.back();
        }
        const double h = p * static_cast<double>(n - 1);
        const size_t i = static_cast<size_t>(std::floor(h));
        const double frac = h - static_cast<double>(i);
        const size_t j = (i + 1 < n) ? i + 1 : n - 1;
        return sorted[i] + frac * (sorted[j] - sorted[i]);
    }

private:
    std::vector<Sample> samples_;
    int64_t watermark_ = std::numeric_limits<int64_t>::min();
};

}  // namespace gsb::bench
