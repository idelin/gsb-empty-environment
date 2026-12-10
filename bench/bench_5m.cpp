// Performance benchmark for gsb::TrendStream.
//
// Feeds N deterministic irregular telemetry points (duplicate bursts, dense
// narrow spans, normal gaps and very long silences on a 1.7e18 ns base) through
// the O(1) streaming engine and reports wall time on a single core.
//
// Usage: gsb_bench [N] [window_points] [scan_calls]
//   N            number of points (default 5,000,000)
//   window       local window capacity (default 64)
//   scan_calls   number of O(W) best-split scans to time after the feed
//                (default 20,000; set 0 to skip)
//
// The process exits non-zero if the 5,000,000-point feed exceeds the contract
// budget of 0.9 s (override with GSB_BENCH_LIMIT_SECONDS).

#include "gsb/stream_trend.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace gsb;

namespace {

struct XorShift {
    std::uint64_t state;
    explicit XorShift(std::uint64_t seed) : state(seed == 0 ? 1ULL : seed) {}
    std::uint64_t next() {
        std::uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return x;
    }
    double unit() {
        return static_cast<double>(next() >> 11) *
               (1.0 / 9007199254740992.0);
    }
};

std::vector<Point> makeTelemetry(std::size_t count, std::uint64_t seed) {
    std::vector<Point> data(count);
    XorShift rng(seed);
    const Time tBase = 1'700'000'000'000'000'000LL;
    Time cursor = tBase;
    for (std::size_t i = 0; i < count; ++i) {
        const int mode = static_cast<int>(i % 100);
        std::int64_t delta;
        if (mode < 12) {
            delta = 0;  // burst of duplicate timestamps
        } else if (mode < 24) {
            delta = 1 + static_cast<std::int64_t>(rng.next() % 5);  // 1..5 ns
        } else if (mode < 92) {
            delta = 50'000 +
                    static_cast<std::int64_t>(rng.next() % 2'000'000);
        } else {
            delta = 10'000'000'000LL +
                    static_cast<std::int64_t>(rng.next() % 90'000'000'000ULL);
        }
        cursor += delta;
        const double offsetNs = static_cast<double>(cursor - tBase);
        double y = 350.0 + 1.5e-9 * offsetNs;  // slow power/latency trend
        y += 30.0 * std::sin(static_cast<double>(i) * 0.013);
        y += (rng.unit() - 0.5) * 12.0;
        if (i % 1'000'000 == 0) y += 150.0;  // periodic regime jumps
        data[i] = Point{cursor, y};
    }
    return data;
}

double secondsSince(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now() - start)
        .count();
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 5'000'000;
    std::size_t window = kDefaultWindowPoints;
    std::size_t scanCalls = 20'000;
    if (argc >= 2) n = static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10));
    if (argc >= 3) window = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    if (argc >= 4) scanCalls = static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10));

    double limitSeconds = 0.9;
    if (const char* env = std::getenv("GSB_BENCH_LIMIT_SECONDS")) {
        limitSeconds = std::atof(env);
    }

    std::printf("gsb_bench: N=%zu window=%zu scan_calls=%zu\n", n, window,
                scanCalls);
    const std::vector<Point> data = makeTelemetry(n, 0x5eed1234ULL);

    // Warm up / code-path stability (small separate stream).
    {
        TrendStream warm(Config{window});
        for (std::size_t i = 0; i < std::min<std::size_t>(window * 4, n); ++i) {
            warm.update(data[i]);
        }
    }

    TrendStream stream(Config{window, kDefaultMinSegmentPoints, 0, false});
    double checksum = 0.0;
    const auto start = std::chrono::steady_clock::now();
    for (const Point& p : data) {
        const TrendResult r = stream.update(p.t, p.y);
        // Mix outputs into the checksum so the compiler cannot elide work.
        checksum += r.slope * 1e12 + r.intercept * 1e-6 + r.changepoint +
                    static_cast<double>(r.status);
    }
    const double feedSeconds = secondsSince(start);
    const double nsPerPoint = feedSeconds * 1e9 / static_cast<double>(n);
    const double mPointsPerSecond =
        static_cast<double>(n) / feedSeconds / 1e6;

    std::printf("feed  : %8.4f s  %8.2f ns/point  %7.2f M points/s  "
                "count=%zu total_seen=%llu invalid=%llu\n",
                feedSeconds, nsPerPoint, mPointsPerSecond, stream.count(),
                static_cast<unsigned long long>(stream.totalSeen()),
                static_cast<unsigned long long>(stream.invalidObservations()));
    std::printf("checksum=%.17g (sink; not a correctness value)\n", checksum);

    bool pass = feedSeconds <= limitSeconds;
    std::printf("contract: %.3f s budget -> %s (limit %.3f s)\n",
                feedSeconds, pass ? "PASS" : "FAIL", limitSeconds);

    if (scanCalls > 0 && stream.count() >= 2 * kDefaultMinSegmentPoints) {
        const auto scanStart = std::chrono::steady_clock::now();
        double scanSink = 0.0;
        for (std::size_t i = 0; i < scanCalls; ++i) {
            const TrendResult r = stream.scanChangepoint();
            scanSink += r.changepoint_best +
                        static_cast<double>(r.changepoint_best_split);
        }
        const double scanSeconds = secondsSince(scanStart);
        std::printf("scan  : %zu calls in %.4f s -> %.1f ns/call (W=%zu), "
                    "sink=%.6g\n",
                    scanCalls, scanSeconds,
                    scanSeconds * 1e9 / static_cast<double>(scanCalls), window,
                    scanSink);
    }

    // A second run at a larger window documents O(W) behavior but is not part
    // of the 0.9 s single-update contract; enable with GSB_BENCH_EXTRA=1.
    if (window <= 128 && n >= 1'000'000 &&
        std::getenv("GSB_BENCH_EXTRA") != nullptr) {
        const std::size_t bigWindow = 256;
        TrendStream big(Config{bigWindow});
        double bigChecksum = 0.0;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < n; ++i) {
            const TrendResult r = big.update(data[i]);
            bigChecksum += r.slope + r.changepoint;
        }
        const double bigSeconds = secondsSince(t0);
        std::printf("feed W=%zu: %8.4f s  %8.2f ns/point  checksum=%.17g\n",
                    bigWindow, bigSeconds,
                    bigSeconds * 1e9 / static_cast<double>(n), bigChecksum);
    }

    return pass ? 0 : 2;
}
