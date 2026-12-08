// Differential correctness tests for gsb::SlidingWindowStats.
//
// Every randomized scenario is compared against a brute-force oracle that
// keeps the live samples in a plain vector, applies the same inclusive
// watermark eviction, extracts the interval, std::sorts the values and
// computes the same linear-interpolation quantiles.

#include "gsb/sliding_window_stats.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;
std::string g_current_test;

void check_failed(const char* file, int line, const char* expr) {
    std::printf("  [FAIL] %s:%d  CHECK(%s) in %s\n", file, line, expr,
                g_current_test.c_str());
    ++g_failures;
}

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                             \
        if (!(cond)) {                                                         \
            check_failed(__FILE__, __LINE__, #cond);                           \
        }                                                                      \
    } while (0)

#define CHECK_TRUE(cond) CHECK(cond)

bool bit_equal_double(double a, double b) {
    uint64_t ba = std::bit_cast<uint64_t>(a);
    uint64_t bb = std::bit_cast<uint64_t>(b);
    return ba == bb;
}

int64_t floor_div64(int64_t value, int64_t divisor) {
    int64_t q = value / divisor;
    int64_t r = value % divisor;
    if (r != 0 && ((r < 0) != (divisor < 0))) {
        --q;
    }
    return q;
}

double canonical(double v) {
    if (v == 0.0) {
        return +0.0;
    }
    if (std::isnan(v)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return v;
}

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) : state(seed) {}

    uint64_t next_u64() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }

    double uniform(double low, double high) {
        const double unit =
            static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
        return low + unit * (high - low);
    }

    int64_t uniform_i64(int64_t low, int64_t high) {
        const uint64_t span = static_cast<uint64_t>(high - low + 1);
        return low + static_cast<int64_t>(next_u64() % span);
    }
};

struct OracleStats {
    uint64_t count = 0;
    long double sum = 0.0L;
    long double sum_comp = 0.0L;
    double min = std::numeric_limits<double>::quiet_NaN();
    double max = std::numeric_limits<double>::quiet_NaN();
    double p50 = std::numeric_limits<double>::quiet_NaN();
    double p95 = std::numeric_limits<double>::quiet_NaN();
    double p99 = std::numeric_limits<double>::quiet_NaN();
};

struct NaiveOracle {
    struct Sample {
        int64_t ts;
        double value;
    };
    std::vector<Sample> samples;
    int64_t watermark = std::numeric_limits<int64_t>::min();

    void insert(int64_t ts, double value) {
        samples.push_back({ts, canonical(value)});
    }

    void advance(int64_t wm) {
        if (wm <= watermark) {
            return;
        }
        watermark = wm;
        samples.erase(
            std::remove_if(samples.begin(), samples.end(),
                           [wm](const Sample& s) { return s.ts <= wm; }),
            samples.end());
    }

    static double percentile_sorted(const std::vector<double>& sorted,
                                    double p) {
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

    OracleStats query(int64_t from, int64_t to) const {
        OracleStats out;
        if (from > to) {
            return out;
        }
        std::vector<double> values;
        for (const Sample& s : samples) {
            if (s.ts >= from && s.ts <= to) {
                values.push_back(s.value);
                // Kahan-compensated oracle summation (long double is double
                // on this platform, so explicit compensation matters).
                const long double y =
                    static_cast<long double>(s.value) - out.sum_comp;
                const long double t = out.sum + y;
                out.sum_comp = (t - out.sum) - y;
                out.sum = t;
            }
        }
        out.count = static_cast<uint64_t>(values.size());
        if (values.empty()) {
            return out;
        }
        std::sort(values.begin(), values.end());
        out.min = values.front();
        out.max = values.back();
        out.p50 = percentile_sorted(values, 0.50);
        out.p95 = percentile_sorted(values, 0.95);
        out.p99 = percentile_sorted(values, 0.99);
        return out;
    }
};

void compare_stats(const gsb::WindowStats& got, const OracleStats& want,
                   const std::string& context) {
    CHECK(got.count == want.count);
    if (want.count == 0) {
        CHECK(got.sum == 0.0);
        CHECK(std::isnan(got.min));
        CHECK(std::isnan(got.max));
        CHECK(std::isnan(got.p50));
        CHECK(std::isnan(got.p95));
        CHECK(std::isnan(got.p99));
        return;
    }

    const double expected_sum = static_cast<double>(want.sum);
    if (!std::isfinite(expected_sum)) {
        // Mixed +/- infinity (or NaN inputs) make the sum NaN on both sides.
        CHECK(std::isnan(got.sum));
    } else {
        const double scale = std::max(1.0, std::fabs(expected_sum));
        const double sum_tol = 1e-10 * scale + 1e-7;
        CHECK(std::fabs(got.sum - expected_sum) <= sum_tol);
    }

    CHECK(bit_equal_double(got.min, want.min));
    CHECK(bit_equal_double(got.max, want.max));
    if (!std::isnan(want.p50)) {
        if (!bit_equal_double(got.p50, want.p50)) {
            std::printf("    p50 mismatch ctx=%s got=%.17g want=%.17g\n",
                        context.c_str(), got.p50, want.p50);
        }
        CHECK(bit_equal_double(got.p50, want.p50));
    }
    if (!bit_equal_double(got.p95, want.p95)) {
        std::printf("    p95 mismatch ctx=%s got=%.17g want=%.17g\n",
                    context.c_str(), got.p95, want.p95);
    }
    CHECK(bit_equal_double(got.p95, want.p95));
    if (!bit_equal_double(got.p99, want.p99)) {
        std::printf("    p99 mismatch ctx=%s got=%.17g want=%.17g\n",
                    context.c_str(), got.p99, want.p99);
    }
    CHECK(bit_equal_double(got.p99, want.p99));
}

void test_empty_and_basic() {
    g_current_test = "empty_and_basic";
    gsb::SlidingWindowStats engine(64);

    gsb::WindowStats empty = engine.query(0, 100);
    CHECK(empty.count == 0);
    CHECK(empty.sum == 0.0);
    CHECK(std::isnan(empty.min) && std::isnan(empty.max));
    CHECK(std::isnan(empty.p50) && std::isnan(empty.p95) &&
          std::isnan(empty.p99));

    gsb::WindowStats inverted = engine.query(100, 0);
    CHECK(inverted.count == 0);
    CHECK(std::isnan(inverted.p99));

    engine.insert(100, 42.0);
    gsb::WindowStats one = engine.query(100, 100);
    CHECK(one.count == 1);
    CHECK(one.sum == 42.0);
    CHECK(one.min == 42.0 && one.max == 42.0);
    CHECK(one.p50 == 42.0 && one.p95 == 42.0 && one.p99 == 42.0);
    CHECK(engine.quantile(100, 100, 0.37) == 42.0);

    // Outside the single sample's timestamp.
    CHECK(engine.query(0, 99).count == 0);
    CHECK(engine.query(101, 200).count == 0);
    CHECK(engine.size() == 1);
    CHECK(engine.bucket_count() == 1);
}

void test_negative_zero() {
    g_current_test = "negative_zero_normalization";
    gsb::SlidingWindowStats engine(1);
    engine.insert(1, -0.0);
    engine.insert(1, +0.0);
    engine.insert(2, -0.0);

    gsb::WindowStats stats = engine.query(1, 2);
    CHECK(stats.count == 3);
    CHECK(stats.min == 0.0 && stats.max == 0.0);
    CHECK(!std::signbit(stats.min));
    CHECK(!std::signbit(stats.p50));
    CHECK(std::bit_cast<uint64_t>(stats.p50) == 0ULL);
    CHECK(stats.sum == 0.0);

    gsb::WindowStats same_ts = engine.query(1, 1);
    CHECK(same_ts.count == 2);
    CHECK(std::bit_cast<uint64_t>(same_ts.p50) == 0ULL);
}

void test_all_equal_skew() {
    g_current_test = "all_equal_extreme_skew";
    const uint64_t n = 20000;
    gsb::SlidingWindowStats engine(37);
    for (uint64_t i = 0; i < n; ++i) {
        engine.insert(static_cast<int64_t>(i * 3), 7.0);
    }
    gsb::WindowStats stats = engine.query(0, static_cast<int64_t>(n * 3));
    CHECK(stats.count == n);
    CHECK(stats.min == 7.0 && stats.max == 7.0);
    CHECK(stats.p50 == 7.0 && stats.p95 == 7.0 && stats.p99 == 7.0);
    CHECK(stats.sum == static_cast<double>(n) * 7.0);
    for (double p : {0.0, 0.01, 0.5, 0.999, 1.0}) {
        CHECK(engine.quantile(0, static_cast<int64_t>(n * 3), p) == 7.0);
    }

    // All-equal with mixed signed zeros.
    gsb::SlidingWindowStats zeros(8);
    for (int i = 0; i < 5000; ++i) {
        zeros.insert(i, (i & 1) ? -0.0 : 0.0);
    }
    gsb::WindowStats z = zeros.query(0, 4999);
    CHECK(z.count == 5000);
    CHECK(std::bit_cast<uint64_t>(z.p99) == 0ULL);
    CHECK(z.sum == 0.0);
}

void test_duplicate_timestamps_and_interpolation() {
    g_current_test = "duplicate_timestamps_multiset";
    gsb::SlidingWindowStats engine(10);
    const std::vector<double> values = {3.0, 1.0, 2.0, 1.0, 3.0};
    for (double v : values) {
        engine.insert(5, v);  // identical timestamp, multiset
    }
    gsb::WindowStats stats = engine.query(5, 5);
    CHECK(stats.count == 5);
    CHECK(stats.min == 1.0 && stats.max == 3.0);
    CHECK(stats.p50 == 2.0);  // sorted [1,1,2,3,3], h=2 -> 2
    CHECK(stats.p95 == 3.0);  // h=3.8 -> 3 + 0.8*(3-3)
    CHECK(stats.p99 == 3.0);
    CHECK(stats.sum == 10.0);

    gsb::SlidingWindowStats two(1);
    two.insert(0, 0.0);
    two.insert(1, 10.0);
    gsb::WindowStats t = two.query(0, 1);
    CHECK(t.p50 == 5.0);
    CHECK(t.p95 == 9.5);
    CHECK(t.p99 == 9.9);
    CHECK(t.min == 0.0 && t.max == 10.0);
    CHECK(engine.bucket_count() == 1);
}

void test_stable_sum() {
    g_current_test = "float64_numerical_stability";
    gsb::SlidingWindowStats engine(1024);
    engine.insert(0, 1e16);
    const int kOnes = 100000;
    for (int i = 1; i <= kOnes; ++i) {
        engine.insert(i, 1.0);
    }
    gsb::WindowStats stats = engine.query(0, kOnes);
    // A naive double accumulator loses every +1 once the sum is 1e16 (ULP 2);
    // Kahan compensation recovers the small contributions.
    const double expected = 1e16 + static_cast<double>(kOnes);
    CHECK(std::fabs(stats.sum - expected) <= 2.0);

    // Cancellation-heavy series must stay close to a long-double oracle.
    gsb::SlidingWindowStats cancel(64);
    NaiveOracle oracle;
    SplitMix64 rng(12345);
    long double oracle_sum = 0.0L;
    for (int i = 0; i < 200000; ++i) {
        double v = rng.uniform(-1e9, 1e9);
        if (i % 7 == 0) {
            v = 1e12;
        } else if (i % 7 == 1) {
            v = -1e12;
        }
        cancel.insert(i, v);
        oracle.insert(i, v);
        oracle_sum += static_cast<long double>(v);
    }
    gsb::WindowStats c = cancel.query(0, 199999);
    CHECK(std::fabs(c.sum - static_cast<double>(oracle_sum)) <=
          1e-9 * std::fabs(oracle_sum) + 1e-3);
}

void test_extreme_and_inf() {
    g_current_test = "extreme_values_and_infinity";
    gsb::SlidingWindowStats engine(8);
    const std::vector<double> values = {
        -std::numeric_limits<double>::infinity(),
        -1.7976931348623157e308,
        -1.0, 0.0, 1.0,
        1.7976931348623157e308,
        std::numeric_limits<double>::infinity()};
    for (size_t i = 0; i < values.size(); ++i) {
        engine.insert(static_cast<int64_t>(i), values[i]);
    }
    NaiveOracle oracle;
    for (size_t i = 0; i < values.size(); ++i) {
        oracle.insert(static_cast<int64_t>(i), values[i]);
    }
    compare_stats(engine.query(0, 7), oracle.query(0, 7), "extreme");

    // NaN must not crash and must be deterministic.
    gsb::SlidingWindowStats nan_engine(1);
    nan_engine.insert(0, 1.0);
    nan_engine.insert(0, std::numeric_limits<double>::quiet_NaN());
    nan_engine.insert(0, 2.0);
    nan_engine.insert(0, std::numeric_limits<double>::signaling_NaN());
    nan_engine.insert(0, 3.0);
    gsb::WindowStats n1 = nan_engine.query(0, 0);
    gsb::WindowStats n2 = nan_engine.query(0, 0);
    CHECK(n1.count == 5);
    CHECK(std::isnan(n1.sum));
    CHECK(bit_equal_double(n1.p50, n2.p50));
    CHECK(bit_equal_double(n1.p99, n2.p99));
}

void test_watermark_memory_release() {
    g_current_test = "watermark_eviction_and_memory_release";
    const int64_t width = 128;
    gsb::SlidingWindowStats engine(width);
    const int64_t n = 100000;
    for (int64_t ts = 0; ts < n; ++ts) {
        engine.insert(ts, static_cast<double>(ts % 1000) * 0.5);
    }
    const size_t bytes_before = engine.tracked_bytes();
    CHECK(engine.size() == static_cast<uint64_t>(n));
    CHECK(engine.bucket_count() ==
          static_cast<uint64_t>((n + width - 1) / width));
    for (const auto& info : engine.bucket_snapshot()) {
        CHECK(info.count > 0);
    }

    engine.advance_watermark(49999);  // inclusive: keep ts >= 50000
    CHECK(engine.size() == static_cast<uint64_t>(n - 50000));
    // The watermark cuts bucket key 390 (span 49920..50047): it survives with
    // its ts >= 50000 tail, so live keys are floor(50000/128)..floor(99999/128)
    // = 390..781, i.e. 392 buckets.
    const int64_t first_live_key = floor_div64(50000, width);
    const int64_t last_live_key = floor_div64(n - 1, width);
    const int64_t expected_buckets = last_live_key - first_live_key + 1;
    CHECK(engine.bucket_count() == static_cast<uint64_t>(expected_buckets));
    for (const auto& info : engine.bucket_snapshot()) {
        CHECK(info.count > 0);  // no empty buckets may linger
    }

    // Evicted timestamps must be invisible to queries.
    gsb::WindowStats old_region = engine.query(0, 49999);
    CHECK(old_region.count == 0);
    gsb::WindowStats kept = engine.query(50000, 99999);
    CHECK(kept.count == static_cast<uint64_t>(n - 50000));

    const size_t bytes_mid = engine.tracked_bytes();
    CHECK(bytes_mid < bytes_before);

    engine.advance_watermark(n - 1);
    CHECK(engine.size() == 0);
    CHECK(engine.bucket_count() == 0);
    CHECK(engine.query(0, n).count == 0);
    const size_t window_bytes_after = engine.window_bytes();
    CHECK(window_bytes_after * 10 < bytes_before);  // bulk of bucket memory

    // Watermark is monotonic: a stale call is a no-op.
    engine.advance_watermark(500);
    CHECK(engine.watermark() == n - 1);

    // A late sample already at/below the current watermark is discarded on
    // insert (expired late data), so it never occupies a bucket.
    engine.insert(1000, 1.0);
    CHECK(engine.size() == 0);

    // A fresh sample above the watermark is retained and evicted normally.
    engine.insert(n, 2.0);
    CHECK(engine.size() == 1);
    engine.advance_watermark(n);
    CHECK(engine.size() == 0);
    engine.advance_watermark(0);
    CHECK(engine.size() == 0);
}

void test_clear_and_reuse() {
    g_current_test = "clear_and_reuse";
    gsb::SlidingWindowStats engine(32);
    for (int i = 0; i < 1000; ++i) {
        engine.insert(i, static_cast<double>(i));
    }
    CHECK(engine.query(0, 999).count == 1000);
    engine.clear();
    CHECK(engine.size() == 0);
    CHECK(engine.bucket_count() == 0);
    CHECK(engine.query(0, 999).count == 0);
    for (int i = 0; i < 500; ++i) {
        engine.insert(1000 + i, static_cast<double>(i) * 2.0);
    }
    gsb::WindowStats s = engine.query(1000, 1499);
    CHECK(s.count == 500);
    CHECK(s.p50 == 499.0);  // values 0,2,...,998; h=249.5 -> 498+0.5*2
}

void run_randomized_config(uint64_t seed, int64_t width, int inserts,
                           int queries) {
    g_current_test = "random_diff_w" + std::to_string(width) + "_s" +
                     std::to_string(seed);
    gsb::SlidingWindowStats engine(width);
    NaiveOracle oracle;
    SplitMix64 rng(seed);

    const int64_t ts_span = 400000;
    int watermark_step = 0;
    for (int i = 0; i < inserts; ++i) {
        int64_t ts;
        const int kind = static_cast<int>(rng.next_u64() % 100);
        if (kind < 60) {
            ts = rng.uniform_i64(0, ts_span);  // fully out of order
        } else if (kind < 85) {
            ts = static_cast<int64_t>(i % (ts_span + 1));  // monotonic burst
        } else {
            ts = rng.uniform_i64(-20000, ts_span + 20000);  // edge spread
        }

        double value;
        const int vkind = static_cast<int>(rng.next_u64() % 100);
        if (vkind < 3) {
            value = -0.0;
        } else if (vkind < 6) {
            value = 0.0;
        } else if (vkind < 8) {
            value = std::numeric_limits<double>::infinity();
        } else if (vkind < 10) {
            value = -std::numeric_limits<double>::infinity();
        } else if (vkind < 20) {
            value = rng.uniform(-1e15, 1e15);
        } else {
            value = rng.uniform(-1e6, 1e6);
        }

        engine.insert(ts, value);
        oracle.insert(ts, value);

        if ((i + 1) % 2000 == 0) {
            const int64_t wm = static_cast<int64_t>(watermark_step) * 5000 +
                               rng.uniform_i64(0, 1000);
            ++watermark_step;
            engine.advance_watermark(wm);
            oracle.advance(wm);
            CHECK(engine.size() == oracle.samples.size());
            std::set<int64_t> expected_keys;
            for (const auto& s : oracle.samples) {
                expected_keys.insert(floor_div64(s.ts, width));
            }
            CHECK(engine.bucket_count() == expected_keys.size());
        }
    }

    for (int q = 0; q < queries; ++q) {
        const int64_t lo = rng.uniform_i64(-5000, ts_span + 5000);
        const int64_t hi = rng.uniform_i64(-5000, ts_span + 5000);
        gsb::WindowStats got = engine.query(lo, hi);
        OracleStats want = oracle.query(lo, hi);
        compare_stats(got, want,
                      "q=" + std::to_string(q) + " [" +
                          std::to_string(lo) + "," + std::to_string(hi) +
                          "] w=" + std::to_string(width));

        // Arbitrary quantile must agree with the oracle percentile.
        const double p = rng.uniform(0.0, 1.0);
        const double eng_q = engine.quantile(lo, hi, p);
        std::vector<double> vals;
        for (const auto& s : oracle.samples) {
            if (s.ts >= lo && s.ts <= hi) {
                vals.push_back(canonical(s.value));
            }
        }
        if (vals.empty()) {
            CHECK(std::isnan(eng_q));
        } else {
            std::sort(vals.begin(), vals.end());
            const double ref_q = NaiveOracle::percentile_sorted(vals, p);
            CHECK(bit_equal_double(eng_q, ref_q));
        }
    }

    // Final full-range comparison.
    compare_stats(engine.query(-100000, ts_span + 100000),
                  oracle.query(-100000, ts_span + 100000), "final");
    CHECK(engine.size() == oracle.samples.size());
}

void test_same_timestamp_massive() {
    g_current_test = "massive_same_timestamp";
    gsb::SlidingWindowStats engine(64);
    NaiveOracle oracle;
    SplitMix64 rng(777);
    const int n = 100000;
    for (int i = 0; i < n; ++i) {
        double v = rng.uniform(-100, 100);
        engine.insert(12345, v);
        oracle.insert(12345, v);
    }
    CHECK(engine.bucket_count() == 1);
    compare_stats(engine.query(12345, 12345), oracle.query(12345, 12345),
                  "massive-same-ts");
    engine.advance_watermark(12345);
    CHECK(engine.size() == 0);
    CHECK(engine.bucket_count() == 0);
}

}  // namespace

int main() {
    test_empty_and_basic();
    test_negative_zero();
    test_all_equal_skew();
    test_duplicate_timestamps_and_interpolation();
    test_stable_sum();
    test_extreme_and_inf();
    test_watermark_memory_release();
    test_clear_and_reuse();
    test_same_timestamp_massive();

    const int64_t widths[] = {1, 16, 64, 128, 1000, 64000};
    uint64_t seed = 0x67736230303031ULL;
    for (int64_t width : widths) {
        run_randomized_config(seed++, width, 120000, 1200);
    }
    run_randomized_config(0xABCDEF1234567890ULL, 64, 200000, 2000);
    run_randomized_config(0x0123456789ABCDEFULL, 7, 80000, 1500);

    std::printf("\nGSB correctness: %d checks, %d failures\n", g_checks,
                g_failures);
    if (g_failures == 0) {
        std::printf("ALL CORRECTNESS TESTS PASSED\n");
        return 0;
    }
    std::printf("CORRECTNESS TESTS FAILED\n");
    return 1;
}
