// Fast smoke stress used by CTest: exercises writes, watermark eviction and
// queries at a reduced scale and cross-checks a sample of queries against a
// brute-force shadow vector. The full 10M acceptance benchmark lives in
// bench/bench_main.cpp.

#include "gsb/sliding_window_stats.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <string_view>

namespace {

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t next() {
        uint64_t z = (s += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double uniform(double lo, double hi) {
        double u = static_cast<double>(next() >> 11) *
                   (1.0 / 9007199254740992.0);
        return lo + u * (hi - lo);
    }
};

}  // namespace

int main(int argc, char** argv) {
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--quick") {
            quick = true;
        }
    }
    (void)quick;

    constexpr int64_t kBucketTicks = 64000;
    constexpr int kOps = 300000;
    constexpr int64_t kDt = 1000;
    constexpr int64_t kRetain = 200'000'000;

    gsb::SlidingWindowStats engine(kBucketTicks);
    std::vector<std::pair<int64_t, double>> shadow;
    shadow.reserve(250000);
    Rng rng(20261209);

    uint64_t sink = 0;
    const auto start = std::chrono::steady_clock::now();

    int64_t logical_clock = 0;
    uint64_t write_count = 0;
    for (int op = 0; op < kOps; ++op) {
        const uint64_t u = rng.next() % 100;
        if (u < 62) {
            logical_clock += kDt;
            ++write_count;
            const int64_t jitter =
                static_cast<int64_t>(rng.next() % 48001) - 24000;
            const int64_t ts = logical_clock + jitter;
            const double value = rng.uniform(-1000.0, 1000.0);
            engine.insert(ts, value);
            shadow.emplace_back(ts, value == 0.0 ? +0.0 : value);
        } else if (u < 74) {
            const int64_t wm = logical_clock - kRetain;
            engine.advance_watermark(wm);
            shadow.erase(
                std::remove_if(shadow.begin(), shadow.end(),
                               [wm](const auto& p) { return p.first <= wm; }),
                shadow.end());
        } else {
            const int64_t lo =
                logical_clock - kRetain + static_cast<int64_t>(rng.next() %
                                                               kRetain);
            const int64_t hi = lo + static_cast<int64_t>(rng.next() % 200000);
            gsb::WindowStats stats = engine.query(lo, hi);
            sink += stats.count;
            sink += static_cast<uint64_t>(stats.p99 * 1000.0);

            // Brute-force cross-check for this query.
            std::vector<double> values;
            for (const auto& [ts, v] : shadow) {
                if (ts >= lo && ts <= hi) {
                    values.push_back(v);
                }
            }
            if (stats.count != values.size()) {
                std::printf("smoke mismatch: engine=%llu shadow=%zu\n",
                            static_cast<unsigned long long>(stats.count),
                            values.size());
                return 1;
            }
            if (!values.empty()) {
                std::sort(values.begin(), values.end());
                const size_t n = values.size();
                const double h = 0.99 * static_cast<double>(n - 1);
                const size_t i = static_cast<size_t>(h);
                const double f = h - static_cast<double>(i);
                const size_t j = (i + 1 < n) ? i + 1 : n - 1;
                const double ref = values[i] + f * (values[j] - values[i]);
                if (stats.p99 != ref) {
                    std::printf("smoke p99 mismatch: engine=%.17g ref=%.17g\n",
                                stats.p99, ref);
                    return 1;
                }
            }
        }
    }

    const auto end = std::chrono::steady_clock::now();
    const double elapsed_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - start)
            .count();
    const double ns_per_op = elapsed_ns / static_cast<double>(kOps);

    std::printf("smoke bench: ops=%d writes=%llu live=%llu buckets=%llu "
                "tracked_mb=%.2f ns/op=%.1f sink=%llu\n",
                kOps, static_cast<unsigned long long>(write_count),
                static_cast<unsigned long long>(engine.size()),
                static_cast<unsigned long long>(engine.bucket_count()),
                engine.tracked_bytes() / 1048576.0, ns_per_op,
                static_cast<unsigned long long>(sink));
    std::printf("SMOKE BENCH OK\n");
    return 0;
}
