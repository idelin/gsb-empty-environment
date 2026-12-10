#include "streaming_correlation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace {

constexpr std::uint64_t kSamples = 10'000'000;
constexpr std::size_t kChunk = 4096;

class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}

    double unit() {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<double>(state_ >> 11) * 0x1.0p-53;
    }

    double symmetric() {
        return unit() * 2.0 - 1.0;
    }

private:
    std::uint64_t state_;
};

double seconds_since(std::chrono::steady_clock::time_point start) {
    const auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(end - start).count();
}

struct Measurement {
    double seconds;
    double correlation;
    std::uint64_t count;
};

Measurement run_incremental(std::uint64_t seed) {
    streamcorr::BivariateCorrelation correlation;
    Rng rng(seed);
    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t i = 0; i < kSamples; ++i) {
        const double noise = rng.symmetric();
        const double x = 1.0e9 + noise;
        const double y = -1.0e9 + 0.75 * noise + 0.25 * rng.symmetric();
        correlation.add(x, y);
    }
    const double seconds = seconds_since(start);
    const auto result = correlation.result();
    return {seconds, result.value, result.count};
}

Measurement run_batch(std::uint64_t seed) {
    streamcorr::BivariateCorrelation correlation;
    Rng rng(seed);
    std::uint64_t remaining = kSamples;
    const auto start = std::chrono::steady_clock::now();

    while (remaining != 0) {
        const std::size_t count =
            static_cast<std::size_t>(std::min<std::uint64_t>(remaining, kChunk));
        double x[kChunk];
        double y[kChunk];
        for (std::size_t i = 0; i < count; ++i) {
            const double noise = rng.symmetric();
            x[i] = 1.0e9 + noise;
            y[i] = -1.0e9 + 0.75 * noise + 0.25 * rng.symmetric();
        }
        correlation.add_batch(x, y, count);
        remaining -= count;
    }

    const double seconds = seconds_since(start);
    const auto result = correlation.result();
    return {seconds, result.value, result.count};
}

void report(std::string_view name, const Measurement& measurement) {
    const double throughput =
        static_cast<double>(measurement.count) / measurement.seconds;
    std::cout << std::left << std::setw(13) << name
              << " samples=" << measurement.count
              << " seconds=" << std::fixed << std::setprecision(6)
              << measurement.seconds
              << " samples/s=" << std::setprecision(0) << throughput
              << " r=" << std::setprecision(9) << measurement.correlation
              << '\n';
}

} // namespace

int main() {
    Measurement best_incremental{1.0e9, 0.0, 0};
    Measurement best_batch{1.0e9, 0.0, 0};

    for (std::uint64_t trial = 0; trial < 3; ++trial) {
        const Measurement incremental = run_incremental(0x1234U + trial * 7919U);
        const Measurement batch = run_batch(0x5678U + trial * 7919U);
        if (incremental.seconds < best_incremental.seconds) {
            best_incremental = incremental;
        }
        if (batch.seconds < best_batch.seconds) {
            best_batch = batch;
        }
    }

    report("incremental", best_incremental);
    report("batch/chunked", best_batch);

    const bool fast_enough =
        best_incremental.seconds < 1.0 && best_batch.seconds < 1.0;
    if (!fast_enough) {
        std::cerr << "throughput target of 10M samples/second not met\n";
        return 1;
    }
    return 0;
}
