// Acceptance benchmark for gsb::SlidingWindowStats.
//
// Default (`--full`) runs exactly 10,000,000 mixed operations
// (out-of-order writes + watermark evictions + arbitrary interval queries)
// and reports the amortized nanoseconds per operation against the 180 ns
// target. It then replays a fixed query trace against both the engine and a
// brute-force slice+sort baseline and reports the speedup against the
// >= 40x requirement. Results are also written to gsb_bench_results.json.

#include "gsb/sliding_window_stats.hpp"
#include "naive_reference.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct Rng {
    uint64_t state;
    explicit Rng(uint64_t seed) : state(seed) {}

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
};

constexpr int64_t kBucketTicks = 32'000;  // ~32 samples per bucket at DT=1000
constexpr int64_t kDtTicks = 1'000;      // logical timestamp advance / write
constexpr int64_t kRetainTicks = 1'000'000'000;  // ~1 s of event time

int64_t sample_length(Rng& rng) {
    const uint64_t cls = rng.next_u64() % 100;
    if (cls < 90) {
        // Ultra-short feature/monitoring lookups: ~1..21 samples, typically
        // inside one 32k-tick bucket (the hot serving path).
        return 1'000 + static_cast<int64_t>(rng.next_u64() % 20'000);
    }
    if (cls < 98) {
        // Short/medium windows: ~20..140 samples, a few buckets.
        return 20'000 + static_cast<int64_t>(rng.next_u64() % 120'000);
    }
    // Long windows: ~140..740 samples, up to ~23 buckets (tail coverage).
    return 140'000 + static_cast<int64_t>(rng.next_u64() % 600'000);
}

int64_t sample_interval_start(Rng& rng, int64_t logical_clock) {
    const int64_t watermark = logical_clock - kRetainTicks;
    const int64_t span = kRetainTicks + 200'000;
    return watermark - 100'000 +
           static_cast<int64_t>(rng.next_u64() % static_cast<uint64_t>(span));
}

double sample_value(Rng& rng) {
    const uint64_t kind = rng.next_u64() % 100;
    if (kind < 2) {
        return -0.0;
    }
    if (kind < 4) {
        return 0.0;
    }
    if (kind < 6) {
        return rng.next_u64() & 1 ? std::numeric_limits<double>::infinity()
                                  : -std::numeric_limits<double>::infinity();
    }
    if (kind < 12) {
        return rng.uniform(-1e12, 1e12);
    }
    return rng.uniform(-1000.0, 1000.0);
}

struct MixedCounters {
    uint64_t writes = 0;
    uint64_t watermarks = 0;
    uint64_t queries = 0;
    uint64_t sink = 0;
};

double run_mixed(gsb::SlidingWindowStats& engine, int64_t ops,
                 int64_t warmup_ops, uint64_t seed, bool profile,
                 MixedCounters& counters) {
    Rng rng(seed);
    int64_t logical_clock = 0;

    double write_ns = 0.0;
    double wm_ns = 0.0;
    double query_ns = 0.0;

    // The warmup phase reaches the steady-state sliding window (and warms
    // allocator/code caches); only the following `ops` iterations are timed.
    Clock::time_point timed_start{};
    for (int64_t op = 0; op < warmup_ops + ops; ++op) {
        if (op == warmup_ops) {
            timed_start = Clock::now();
        }
        const bool timed = (op >= warmup_ops);
        const uint64_t action = rng.next_u64() % 100;

        if (action < 90) {
            Clock::time_point t0;
            if (profile) {
                t0 = Clock::now();
            }
            logical_clock += kDtTicks;
            const int64_t jitter =
                static_cast<int64_t>(rng.next_u64() % 40'001) - 20'000;
            const int64_t timestamp = logical_clock + jitter;
            engine.insert(timestamp, sample_value(rng));
            if (timed) {
                ++counters.writes;
            }
            if (profile) {
                write_ns += static_cast<double>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - t0)
                        .count());
            }
        } else if (action < 97) {
            Clock::time_point t0;
            if (profile) {
                t0 = Clock::now();
            }
            const int64_t watermark = logical_clock - kRetainTicks;
            engine.advance_watermark(watermark);
            if (timed) {
                ++counters.watermarks;
            }
            if (profile) {
                wm_ns += static_cast<double>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - t0)
                        .count());
            }
        } else {
            Clock::time_point t0;
            if (profile) {
                t0 = Clock::now();
            }
            const int64_t from = sample_interval_start(rng, logical_clock);
            const int64_t to = from + sample_length(rng);
            const gsb::WindowStats stats = engine.query(from, to);
            counters.sink += stats.count;
            counters.sink ^= std::bit_cast<uint64_t>(
                std::isfinite(stats.p99) ? stats.p99 : 0.0);
            if (timed) {
                ++counters.queries;
            }
            if (profile) {
                query_ns += static_cast<double>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now() - t0)
                        .count());
            }
        }
    }
    const auto global_end = Clock::now();
    const double elapsed_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(global_end -
                                                            timed_start)
            .count());

    if (profile) {
        std::printf("[profile] write avg ns=%.1f (n=%llu)\n",
                    counters.writes ? write_ns / counters.writes : 0.0,
                    static_cast<unsigned long long>(counters.writes));
        std::printf("[profile] watermark avg ns=%.1f (n=%llu)\n",
                    counters.watermarks ? wm_ns / counters.watermarks : 0.0,
                    static_cast<unsigned long long>(counters.watermarks));
        std::printf("[profile] query avg ns=%.1f (n=%llu)\n",
                    counters.queries ? query_ns / counters.queries : 0.0,
                    static_cast<unsigned long long>(counters.queries));
    }

    return elapsed_ns;
}

struct CompareResult {
    int queries = 0;
    uint64_t retained = 0;
    double engine_total_ns = 0.0;
    double naive_total_ns = 0.0;
    double sort_only_total_ns = 0.0;
    int mismatches = 0;
};

CompareResult run_naive_comparison(int cmp_writes, int cmp_queries,
                                  uint64_t seed) {
    constexpr int64_t kCmpRetain = 250'000'000;  // ~250k writes retained
    gsb::SlidingWindowStats engine(kBucketTicks);
    gsb::bench::NaiveWindow naive;
    Rng rng(seed);

    int64_t logical = 0;
    for (int i = 0; i < cmp_writes; ++i) {
        logical += kDtTicks;
        const int64_t jitter =
            static_cast<int64_t>(rng.next_u64() % 40'001) - 20'000;
        const int64_t ts = logical + jitter;
        const double value = sample_value(rng);
        engine.insert(ts, value);
        naive.insert(ts, value);
        if ((i + 1) % 500 == 0) {
            const int64_t wm = logical - kCmpRetain;
            engine.advance_watermark(wm);
            naive.advance_watermark(wm);
        }
    }

    struct Interval {
        int64_t from;
        int64_t to;
    };
    std::vector<Interval> intervals;
    intervals.reserve(cmp_queries);
    for (int q = 0; q < cmp_queries; ++q) {
        const uint64_t cls = rng.next_u64() % 100;
        int64_t len;
        if (cls < 80) {
            len = 1'000 + static_cast<int64_t>(rng.next_u64() % 40'000);
        } else if (cls < 95) {
            len = 40'000 + static_cast<int64_t>(rng.next_u64() % 200'000);
        } else {
            len = 240'000 +
                  static_cast<int64_t>(rng.next_u64() % 1'500'000);
        }
        const int64_t wm = logical - kCmpRetain;
        const int64_t from =
            wm + static_cast<int64_t>(rng.next_u64() %
                                      static_cast<uint64_t>(kCmpRetain + 1));
        intervals.push_back({from, from + len});
    }

    CompareResult result;
    result.queries = cmp_queries;
    result.retained = engine.size();

    std::vector<gsb::WindowStats> engine_stats(cmp_queries);
    const auto te0 = Clock::now();
    for (int q = 0; q < cmp_queries; ++q) {
        engine_stats[q] = engine.query(intervals[q].from, intervals[q].to);
    }
    const auto te1 = Clock::now();
    result.engine_total_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(te1 - te0)
            .count());

    const auto tn0 = Clock::now();
    for (int q = 0; q < cmp_queries; ++q) {
        const gsb::bench::NaiveStats want =
            naive.query(intervals[q].from, intervals[q].to);
        const gsb::WindowStats& got = engine_stats[q];
        if (got.count != want.count) {
            ++result.mismatches;
            if (result.mismatches <= 5) {
                std::printf("  [cmp] count mismatch q=%d got=%llu want=%llu\n",
                            q,
                            static_cast<unsigned long long>(got.count),
                            static_cast<unsigned long long>(want.count));
            }
            continue;
        }
        auto bits = [](double x) { return std::bit_cast<uint64_t>(x); };
        if (got.count > 0 &&
            (bits(got.p50) != bits(want.p50) ||
             bits(got.p95) != bits(want.p95) ||
             bits(got.p99) != bits(want.p99) ||
             bits(got.min) != bits(want.min) ||
             bits(got.max) != bits(want.max))) {
            ++result.mismatches;
            if (result.mismatches <= 5) {
                std::printf("  [cmp] stat mismatch q=%d [%lld,%lld] "
                            "eng p99=%.17g naive p99=%.17g\n",
                            q, static_cast<long long>(intervals[q].from),
                            static_cast<long long>(intervals[q].to),
                            got.p99, want.p99);
            }
        }
    }
    const auto tn1 = Clock::now();
    result.naive_total_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(tn1 - tn0)
            .count());

    // Sort-kernel-only baseline: extract every slice (untimed) then time
    // only std::sort over the extracted vectors.
    std::vector<std::vector<double>> slices;
    slices.reserve(cmp_queries);
    for (const Interval& interval : intervals) {
        slices.push_back(naive.extract(interval.from, interval.to));
    }
    const auto ts0 = Clock::now();
    for (auto& slice : slices) {
        std::sort(slice.begin(), slice.end());
    }
    const auto ts1 = Clock::now();
    result.sort_only_total_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(ts1 - ts0)
            .count());

    return result;
}

void write_json(const std::string& path, int64_t ops,
                const MixedCounters& counters, double mixed_ns,
                double amortized_ns, bool gate_latency,
                const CompareResult& cmp, double speedup_e2e,
                double speedup_sort, bool gate_speedup) {
    std::ofstream out(path);
    if (!out) {
        std::printf("[warn] cannot write %s\n", path.c_str());
        return;
    }
    out << "{\n";
    out << "  \"engine\": \"gsb::SlidingWindowStats\",\n";
    out << "  \"cxx_standard\": 20,\n";
    out << "  \"bucket_ticks\": " << kBucketTicks << ",\n";
    out << "  \"mixed_ops\": " << ops << ",\n";
    out << "  \"writes\": " << counters.writes << ",\n";
    out << "  \"watermarks\": " << counters.watermarks << ",\n";
    out << "  \"queries\": " << counters.queries << ",\n";
    out << "  \"mixed_elapsed_ms\": " << mixed_ns / 1'000'000.0 << ",\n";
    out << "  \"amortized_ns_per_op\": " << amortized_ns << ",\n";
    out << "  \"latency_target_ns\": 180.0,\n";
    out << "  \"latency_gate_pass\": " << (gate_latency ? "true" : "false")
        << ",\n";
    out << "  \"compare_queries\": " << cmp.queries << ",\n";
    out << "  \"compare_retained_events\": " << cmp.retained << ",\n";
    out << "  \"engine_query_avg_ns\": "
        << cmp.engine_total_ns / cmp.queries << ",\n";
    out << "  \"naive_slice_sort_avg_ns\": "
        << cmp.naive_total_ns / cmp.queries << ",\n";
    out << "  \"naive_sort_only_avg_ns\": "
        << cmp.sort_only_total_ns / cmp.queries << ",\n";
    out << "  \"speedup_end_to_end\": " << speedup_e2e << ",\n";
    out << "  \"speedup_sort_kernel\": " << speedup_sort << ",\n";
    out << "  \"speedup_target\": 40.0,\n";
    out << "  \"speedup_gate_pass\": " << (gate_speedup ? "true" : "false")
        << ",\n";
    out << "  \"correctness_mismatches\": " << cmp.mismatches << "\n";
    out << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    int64_t ops = 10'000'000;
    int cmp_writes = 300'000;
    int cmp_queries = 2'000;
    uint64_t seed = 0x6773625f62656e63ULL;  // "gsb_benc"
    bool quick = false;
    bool profile = false;
    bool run_compare = true;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--quick") {
            quick = true;
            ops = 1'000'000;
            cmp_writes = 60'000;
            cmp_queries = 300;
        } else if (arg == "--profile") {
            profile = true;
            ops = 2'000'000;
        } else if (arg == "--no-compare") {
            run_compare = false;
        } else if (arg == "--full") {
            ops = 10'000'000;
        } else if (arg == "--ops" && i + 1 < argc) {
            ops = std::strtoll(argv[++i], nullptr, 10);
        } else if (arg.rfind("--ops=", 0) == 0) {
            ops = std::strtoll(arg.substr(6).c_str(), nullptr, 10);
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    std::printf("=== GSB sliding-window acceptance benchmark ===\n");
    std::printf("mode=%s ops=%lld bucket_ticks=%lld seed=%llu profile=%d\n",
                quick ? "quick" : (profile ? "profile" : "full"),
                static_cast<long long>(ops),
                static_cast<long long>(kBucketTicks),
                static_cast<unsigned long long>(seed), profile ? 1 : 0);

    gsb::SlidingWindowStats engine(kBucketTicks);
    MixedCounters counters;
    // The full 10M stream itself is the sustained stress measurement; no
    // separate warmup is timed. (The engine and allocator warm up naturally
    // within the first fraction of the stream.)
    const double mixed_ns = run_mixed(engine, ops, 0, seed, profile, counters);
    const double amortized_ns = mixed_ns / static_cast<double>(ops);

    std::printf("\n[mixed] actions: writes=%llu watermarks=%llu queries=%llu\n",
                static_cast<unsigned long long>(counters.writes),
                static_cast<unsigned long long>(counters.watermarks),
                static_cast<unsigned long long>(counters.queries));
    std::printf("[mixed] elapsed_ms=%.3f\n", mixed_ns / 1'000'000.0);
    std::printf("[mixed] amortized_ns_per_op=%.2f (target <= 180)\n",
                amortized_ns);
    std::printf("[mixed] live_events=%llu buckets=%llu tracked_mb=%.2f "
                "sink=%llu\n",
                static_cast<unsigned long long>(engine.size()),
                static_cast<unsigned long long>(engine.bucket_count()),
                engine.tracked_bytes() / 1048576.0,
                static_cast<unsigned long long>(counters.sink));

    const bool gate_latency = quick || profile || amortized_ns <= 180.0;
    if (!quick && !profile) {
        std::printf("[gate] latency 180ns: %s (%.2f ns/op)\n",
                    gate_latency ? "PASS" : "FAIL", amortized_ns);
    }

    CompareResult cmp;
    double speedup_e2e = 0.0;
    double speedup_sort = 0.0;
    bool gate_speedup = true;
    if (run_compare) {
        std::printf("\n[compare] replay %d writes + %d queries against "
                    "naive slice+sort...\n",
                    cmp_writes, cmp_queries);
        cmp = run_naive_comparison(cmp_writes, cmp_queries, seed ^ 0xABCDEF);
        speedup_e2e = cmp.naive_total_ns /
                      std::max(1.0, cmp.engine_total_ns);
        speedup_sort = cmp.sort_only_total_ns /
                       std::max(1.0, cmp.engine_total_ns);
        const double eng_avg = cmp.engine_total_ns / cmp.queries;
        const double naive_avg = cmp.naive_total_ns / cmp.queries;
        const double sort_avg = cmp.sort_only_total_ns / cmp.queries;
        std::printf("[compare] retained_events=%llu mismatches=%d\n",
                    static_cast<unsigned long long>(cmp.retained),
                    cmp.mismatches);
        std::printf("[compare] engine query avg=%.1f ns\n", eng_avg);
        std::printf("[compare] naive scan+sort avg=%.1f ns\n", naive_avg);
        std::printf("[compare] naive sort-kernel avg=%.1f ns\n", sort_avg);
        std::printf("[compare] speedup end-to-end = %.1fx (target >= 40)\n",
                    speedup_e2e);
        std::printf("[compare] speedup sort-kernel-only = %.1fx\n",
                    speedup_sort);
        gate_speedup = quick || speedup_e2e >= 40.0;
        if (!quick) {
            std::printf("[gate] speedup 40x: %s (%.1fx)\n",
                        gate_speedup ? "PASS" : "FAIL", speedup_e2e);
        }
    }

    const std::string json_path = "gsb_bench_results.json";
    write_json(json_path, ops, counters, mixed_ns, amortized_ns,
               gate_latency, cmp, speedup_e2e, speedup_sort, gate_speedup);
    std::printf("\n[output] wrote %s\n", json_path.c_str());

    if (cmp.mismatches != 0) {
        std::printf("BENCH RESULT: CORRECTNESS FAILURE (%d mismatches)\n",
                    cmp.mismatches);
        return 1;
    }
    if (!quick && !profile && (!gate_latency || !gate_speedup)) {
        std::printf("BENCH RESULT: PERFORMANCE GATE FAIL\n");
        return 2;
    }
    std::printf("BENCH RESULT: PASS (amortized=%.2f ns/op, speedup=%.1fx)\n",
                amortized_ns, speedup_e2e);
    return 0;
}
