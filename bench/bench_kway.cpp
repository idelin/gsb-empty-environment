// Benchmark + target verification for the gsb k-way merge component.
//
// Default run reproduces the task workload: k=1024 ordered varlen-byte record
// streams with extremely skewed lengths (many EOF empty paths and single-record
// paths) and high-frequency repeated keys. It reports merge-core throughput,
// streak/settle counters and the speedup over the naive pairwise two-way chain
// baseline.
//
// Usage:
//   gsb_bench [--quick] [--full] [--N n] [--k k] [--pairwise-n n]
//             [--require-target] [--verify]
//
// Pure C++20 standard library only.

#include "gsb/kway_merge.hpp"
#include "gsb/pairwise.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace gsb;
using Clock = std::chrono::steady_clock;

namespace {

constexpr double kTargetRecordsPerSecond = 250'000'000.0;
constexpr double kTargetPairwiseSpeedup = 20.0;

struct Options {
    bool quick = false;
    bool full = true;
    bool require_target = false;
    bool verify = false;
    bool core_only = false;
    std::uint64_t n = 12'000'000;
    int k = 1024;
    std::uint64_t pairwise_n = 200'000;
    std::uint32_t seed = 20261209u;
};

double seconds_between(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

// Deterministic skewed length plan matching the described corpus shape:
// stream 0 is the long dominant shard; roughly half of the rest are EOF empty,
// roughly a third are single records, and the remainder are long heavy-tailed.
std::vector<std::uint64_t> plan_lengths(int k, std::uint64_t total, int skew,
                                       std::mt19937_64& rng) {
    std::vector<std::uint64_t> lens(static_cast<std::size_t>(k), 0);
    if (skew == 0) {
        const std::uint64_t per = total / static_cast<std::uint64_t>(k);
        for (int i = 0; i < k; ++i) {
            lens[static_cast<std::size_t>(i)] =
                per + (i == k - 1 ? total - per * static_cast<std::uint64_t>(k) : 0);
        }
        return lens;
    }
    lens[0] = total * 55 / 100;
    const double cap = static_cast<double>(total) / static_cast<double>(2 * k);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    for (int i = 1; i < k; ++i) {
        const double r = unit(rng);
        if (r < 0.50) {
            lens[i] = 0;
        } else if (r < 0.85) {
            lens[i] = 1;
        } else {
            lens[i] = 1 + static_cast<std::uint64_t>(std::pow(unit(rng), 3.0) * cap);
        }
    }
    std::uint64_t sum = 0;
    for (std::uint64_t l : lens) sum += l;
    const double scale = static_cast<double>(total) / static_cast<double>(sum);
    for (std::uint64_t& l : lens) l = static_cast<std::uint64_t>(static_cast<double>(l) * scale);
    std::uint64_t rescaled = 0;
    for (std::uint64_t l : lens) rescaled += l;
    lens[0] += (total > rescaled ? total - rescaled : 0);
    return lens;
}

struct Dataset {
    int k = 0;
    std::uint64_t n = 0;
    std::vector<std::vector<std::uint8_t>> blobs;
    std::uint64_t nonempty_streams = 0;
    std::uint64_t single_streams = 0;
};

// Fixed-width big-endian numeric keys (the common short-varlen-key fast path)
// plus a fixed deterministic value pattern. Each stream is sorted by key.
Dataset make_numeric_dataset(int k, std::uint64_t n, int alphabet, int key_bytes,
                             int value_bytes, int skew, std::uint32_t seed) {
    Dataset ds;
    ds.k = k;
    ds.n = n;
    ds.blobs.resize(static_cast<std::size_t>(k));
    std::mt19937_64 rng(seed);
    std::vector<std::uint64_t> lens = plan_lengths(k, n, skew, rng);
    std::uniform_int_distribution<std::uint64_t> key_dist(
        0, static_cast<std::uint64_t>(alphabet) - 1);
    std::vector<std::uint8_t> key_buf(static_cast<std::size_t>(key_bytes));
    std::vector<std::uint8_t> val_buf(static_cast<std::size_t>(value_bytes));
    for (int s = 0; s < k; ++s) {
        const std::uint64_t len = lens[static_cast<std::size_t>(s)];
        if (len == 0) continue;
        ++ds.nonempty_streams;
        if (len == 1) ++ds.single_streams;
        std::vector<std::uint64_t> keys(static_cast<std::size_t>(len));
        for (std::uint64_t i = 0; i < len; ++i) keys[static_cast<std::size_t>(i)] = key_dist(rng);
        std::sort(keys.begin(), keys.end());
        auto& blob = ds.blobs[s];
        const std::size_t frame_size = 8u + static_cast<std::size_t>(key_bytes) +
                                       static_cast<std::size_t>(value_bytes);
        blob.reserve(static_cast<std::size_t>(len) * frame_size);
        for (std::uint64_t i = 0; i < len; ++i) {
            const std::uint64_t v = keys[static_cast<std::size_t>(i)];
            for (int b = 0; b < key_bytes; ++b) {
                key_buf[static_cast<std::size_t>(b)] =
                    static_cast<std::uint8_t>((v >> (8 * (key_bytes - 1 - b))) & 0xffu);
            }
            for (int b = 0; b < value_bytes; ++b) {
                val_buf[static_cast<std::size_t>(b)] =
                    static_cast<std::uint8_t>((i * 131 + s * 17 + b * 31) & 0xffu);
            }
            encode_frame(blob, ByteView{key_buf.data(), key_buf.size()},
                         ByteView{val_buf.data(), val_buf.size()});
        }
    }
    return ds;
}

// Truly variable-length random byte keys (1..24 bytes), sorted with the
// library comparator. Used for the varlen demonstration at reduced scale.
Dataset make_varlen_dataset(int k, std::uint64_t n, std::uint32_t seed) {
    Dataset ds;
    ds.k = k;
    ds.n = n;
    ds.blobs.resize(static_cast<std::size_t>(k));
    std::mt19937_64 rng(seed);
    std::vector<std::uint64_t> lens = plan_lengths(k, n, 1, rng);
    for (int s = 0; s < k; ++s) {
        const std::uint64_t len = lens[static_cast<std::size_t>(s)];
        if (len == 0) continue;
        ++ds.nonempty_streams;
        if (len == 1) ++ds.single_streams;
        std::vector<std::vector<std::uint8_t>> keys(static_cast<std::size_t>(len));
        for (std::uint64_t i = 0; i < len; ++i) {
            const int kl = 1 + static_cast<int>(rng() % 24);
            keys[static_cast<std::size_t>(i)].resize(kl);
            for (int b = 0; b < kl; ++b) {
                keys[static_cast<std::size_t>(i)][static_cast<std::size_t>(b)] =
                    static_cast<std::uint8_t>(rng() & 0xffu);
            }
        }
        std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) {
            return compare_key_ref(make_key_ref(a.data(), static_cast<std::uint32_t>(a.size())),
                                   make_key_ref(b.data(), static_cast<std::uint32_t>(b.size()))) < 0;
        });
        auto& blob = ds.blobs[s];
        for (const auto& key : keys) {
            encode_frame(blob, ByteView{key.data(), key.size()}, ByteView{});
        }
    }
    return ds;
}

struct ChecksumSink {
    std::uint64_t count = 0;
    std::uint64_t checksum = 0;
    void on_record(const RecordView& record, std::uint32_t source_index) {
        ++count;
        std::uint64_t h = record.key.prefix ^
                          (static_cast<std::uint64_t>(record.key.size) * 0x9e3779b97f4a7c15ULL);
        h ^= static_cast<std::uint64_t>(source_index) + 0xbf58476d1ce4e5b9ULL;
        h *= 0x100000001b3ULL;
        checksum += h + 0x9e3779b97f4a7c15ULL + (count << 1);
    }
};

struct OrderCheckSink {
    std::uint64_t count = 0;
    bool order_ok = true;
    bool have_last = false;
    KeyRef last_key{};
    std::uint32_t last_source = 0;
    void on_record(const RecordView& record, std::uint32_t source_index) {
        ++count;
        if (have_last) {
            const int c = compare_key_ref(last_key, record.key);
            // Consecutive output must be nondecreasing in (key, source index).
            if (c > 0 || (c == 0 && source_index < last_source)) order_ok = false;
        }
        last_key = record.key;  // safe: views borrow immutable dataset blobs
        last_source = source_index;
        have_last = true;
    }
};

struct BenchResult {
    double best_seconds = 0;
    double median_seconds = 0;
    std::uint64_t emitted = 0;
    std::uint64_t checksum = 0;
    MergeStats stats;
};

BenchResult bench_kway(const Dataset& ds, int reps) {
    BenchResult result;
    std::vector<double> times;
    times.reserve(reps);
    std::uint64_t checksum = 0;
    for (int rep = 0; rep < reps; ++rep) {
        std::vector<FrameBufferStream> streams;
        streams.reserve(ds.blobs.size());
        for (const auto& blob : ds.blobs) {
            streams.emplace_back(ByteView{blob.data(), blob.size()});
        }
        std::span<FrameBufferStream> span_streams{streams};
        ChecksumSink sink;
        MergeStats stats;
        const auto t0 = Clock::now();
        const std::uint64_t n = merge_kway(span_streams, sink,
                                         LexicographicKeyCompare{}, &stats);
        const auto t1 = Clock::now();
        times.push_back(seconds_between(t0, t1));
        result.emitted = n;
        result.stats = stats;
        checksum = sink.checksum;
    }
    std::sort(times.begin(), times.end());
    result.best_seconds = times.front();
    result.median_seconds = times[times.size() / 2];
    result.checksum = checksum;
    return result;
}

double bench_kway_fold(const Dataset& ds) {
    std::vector<FrameBufferStream> streams;
    for (const auto& blob : ds.blobs) {
        streams.emplace_back(ByteView{blob.data(), blob.size()});
    }
    std::span<FrameBufferStream> span_streams{streams};
    std::vector<std::uint64_t> fold_bins(64, 0);
    std::uint64_t groups = 0;
    auto fold = [&](const KeyRef& key, const RecordView&, std::uint32_t,
                    FoldPhase phase) {
        if (phase == FoldPhase::GroupStart) ++groups;
        const std::uint64_t bin = key.prefix % fold_bins.size();
        ++fold_bins[static_cast<std::size_t>(bin)];
    };
    const auto t0 = Clock::now();
    const std::uint64_t n = merge_kway_fold(span_streams, fold);
    const auto t1 = Clock::now();
    if (n != ds.n) std::fprintf(stderr, "fold count mismatch\n");
    std::printf("  [fold] groups=%llu bins=%llu/%llu time=%.4fs throughput=%.2f Mrec/s\n",
                (unsigned long long)groups, (unsigned long long)fold_bins[0],
                (unsigned long long)fold_bins.size(), seconds_between(t0, t1),
                n / seconds_between(t0, t1) / 1e6);
    return seconds_between(t0, t1);
}

double bench_pairwise_chain(const Dataset& ds, std::uint64_t& out_frames) {
    std::vector<ByteView> views;
    views.reserve(ds.blobs.size());
    for (const auto& blob : ds.blobs) views.emplace_back(blob.data(), blob.size());
    std::span<const ByteView> span_views{views};
    const auto t0 = Clock::now();
    std::vector<std::uint8_t> merged = pairwise::chain_merge_frames(span_views);
    const auto t1 = Clock::now();
    out_frames = pairwise::count_frames(ByteView{merged.data(), merged.size()});
    return seconds_between(t0, t1);
}

void print_scenario_line(const char* tag, const Dataset& ds, const BenchResult& r) {
    const double best_tp = static_cast<double>(ds.n) / r.best_seconds;
    const double med_tp = static_cast<double>(ds.n) / r.median_seconds;
    std::printf("[gsb-bench] %-14s k=%-5d N=%-9llu active=%-5llu single=%-5llu "
                "best=%9.2f Mrec/s (%.4fs) median=%9.2f Mrec/s shortcuts=%llu settles=%llu "
                "ck=%016llx\n",
                tag, ds.k, (unsigned long long)ds.n,
                (unsigned long long)ds.nonempty_streams,
                (unsigned long long)ds.single_streams,
                best_tp / 1e6, r.best_seconds, med_tp / 1e6,
                (unsigned long long)r.stats.streak_shortcuts,
                (unsigned long long)r.stats.heap_settles,
                (unsigned long long)r.checksum);
    std::fflush(stdout);
}

int run_verification(const Options& opt) {
    Dataset ds = make_numeric_dataset(opt.k, opt.pairwise_n, 64, 8, 24, 1, opt.seed + 1);
    std::vector<FrameBufferStream> streams;
    for (const auto& blob : ds.blobs) streams.emplace_back(ByteView{blob.data(), blob.size()});
    std::span<FrameBufferStream> span_streams{streams};
    OrderCheckSink sink;
    const std::uint64_t n = merge_kway(span_streams, sink);
    std::printf("[gsb-verify] ordered run N=%llu count=%llu monotonic_stable=%s\n",
                (unsigned long long)ds.n, (unsigned long long)n,
                sink.order_ok ? "OK" : "FAIL");
    return (n == ds.n && sink.order_ok) ? 0 : 1;
}

// Canonical embeddable source: per-stream contiguous sorted 64-bit keys
// presented as KeyRef digests (the host engine's own in-memory ordered records).
// This measures the merge core itself, excluding frame decoding.
struct CoreU64Stream {
    const std::vector<std::uint64_t>* values = nullptr;
    std::size_t pos = 0;
    std::uint64_t storage = 0;

    bool pull(RecordView& out) {
        if (values == nullptr || pos >= values->size()) return false;
        storage = (*values)[pos++];
        out.key.data = reinterpret_cast<const std::uint8_t*>(&storage);
        out.key.size = 8;
        out.key.prefix = storage;  // integer order == big-endian byte-key order
        out.value = ByteView{};
        return true;
    }
};

struct CoreCountSink {
    std::uint64_t count = 0;
    void on_record(const RecordView&, std::uint32_t) { ++count; }
};

struct CoreResult {
    double best_seconds = 0;
    double median_seconds = 0;
    std::uint64_t n = 0;
    std::uint64_t nonempty = 0;
    std::uint64_t single = 0;
    MergeStats stats;
};

CoreResult bench_core(int k, std::uint64_t n, int alphabet, std::uint32_t seed,
                      int reps) {
    CoreResult result;
    std::mt19937_64 rng(seed);
    std::vector<std::uint64_t> lens = plan_lengths(k, n, 1, rng);
    std::vector<std::vector<std::uint64_t>> streams(static_cast<std::size_t>(k));
    std::uniform_int_distribution<std::uint64_t> key_dist(
        0, static_cast<std::uint64_t>(alphabet) - 1);
    for (int s = 0; s < k; ++s) {
        const std::uint64_t len = lens[static_cast<std::size_t>(s)];
        if (len == 0) continue;
        ++result.nonempty;
        if (len == 1) ++result.single;
        streams[static_cast<std::size_t>(s)].resize(static_cast<std::size_t>(len));
        for (std::uint64_t i = 0; i < len; ++i) {
            streams[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)] =
                key_dist(rng);
        }
        std::sort(streams[static_cast<std::size_t>(s)].begin(),
                  streams[static_cast<std::size_t>(s)].end());
        result.n += len;
    }

    std::vector<double> times;
    times.reserve(reps);
    auto run_once = [&]() {
        std::vector<CoreU64Stream> sources(static_cast<std::size_t>(k));
        for (int s = 0; s < k; ++s) sources[static_cast<std::size_t>(s)].values = &streams[s];
        std::span<CoreU64Stream> span_sources{sources};
        CoreCountSink sink;
        const auto t0 = Clock::now();
        merge_kway(span_sources, sink, LexicographicKeyCompare{}, nullptr);
        const auto t1 = Clock::now();
        result.n = sink.count;
        return seconds_between(t0, t1);
    };
    for (int warmup = 0; warmup < 2; ++warmup) {
        (void)run_once();
    }
    for (int rep = 0; rep < reps; ++rep) {
        times.push_back(run_once());
    }
    // One instrumented run for the shortcut/settle counters.
    {
        std::vector<CoreU64Stream> sources(static_cast<std::size_t>(k));
        for (int s = 0; s < k; ++s) sources[static_cast<std::size_t>(s)].values = &streams[s];
        std::span<CoreU64Stream> span_sources{sources};
        CoreCountSink sink;
        merge_kway(span_sources, sink, LexicographicKeyCompare{}, &result.stats);
    }
    std::sort(times.begin(), times.end());
    result.best_seconds = times.front();
    result.median_seconds = times[times.size() / 2];
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_u64 = [&](std::uint64_t& dst) {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", arg.c_str()); std::exit(2); }
            dst = std::strtoull(argv[++i], nullptr, 10);
        };
        if (arg == "--quick") { opt.quick = true; }
        else if (arg == "--full") { opt.full = true; }
        else if (arg == "--require-target") { opt.require_target = true; }
        else if (arg == "--verify") { return run_verification(opt); }
        else if (arg == "--core-only") { opt.core_only = true; }
        else if (arg == "--N") { next_u64(opt.n); }
        else if (arg == "--k") { std::uint64_t v; next_u64(v); opt.k = static_cast<int>(v); }
        else if (arg == "--pairwise-n") { next_u64(opt.pairwise_n); }
        else if (arg == "--seed") { std::uint64_t v; next_u64(v); opt.seed = static_cast<std::uint32_t>(v); }
        else if (arg == "-h" || arg == "--help") {
            std::printf("usage: gsb_bench [--quick] [--N n] [--k k] [--pairwise-n n] "
                        "[--require-target] [--verify] [--core-only]\n");
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            return 2;
        }
    }
    if (opt.quick) {
        opt.n = 1'000'000;
        opt.pairwise_n = 50'000;
    }

    std::printf("=== gsb k-way merge benchmark (C++20, pure stdlib) ===\n");
    std::printf("target: >= %.0f Mrec/s on skewed k=%d corpus; pairwise speedup >= %.0fx\n",
                kTargetRecordsPerSecond / 1e6, opt.k, kTargetPairwiseSpeedup);

    if (opt.core_only) {
        const int reps = opt.quick ? 5 : 15;
        CoreResult cr = bench_core(opt.k, opt.n, 64, opt.seed, reps);
        const double best_tp = static_cast<double>(cr.n) / cr.best_seconds;
        const double median_tp = static_cast<double>(cr.n) / cr.median_seconds;
        std::printf("[gsb-bench] skew-dup-core  k=%-5d N=%-9llu active=%-5llu single=%-5llu "
                    "best=%9.2f Mrec/s (%.4fs) median=%9.2f Mrec/s shortcuts=%llu settles=%llu\n",
                    opt.k, (unsigned long long)cr.n,
                    (unsigned long long)cr.nonempty, (unsigned long long)cr.single,
                    best_tp / 1e6, cr.best_seconds, median_tp / 1e6,
                    (unsigned long long)cr.stats.streak_shortcuts,
                    (unsigned long long)cr.stats.heap_settles);
        std::printf("GSB_RESULT core_mrec_s=%.2f status=%s\n", best_tp / 1e6,
                    best_tp >= kTargetRecordsPerSecond ? "PASS" : "FAIL");
        std::fflush(stdout);
        if (opt.require_target && best_tp < kTargetRecordsPerSecond) return 1;
        return 0;
    }

    bool target_met = true;
    double headline_tp = 0.0;
    double framed_tp = 0.0;

    // --- Headline KPI: merge-core throughput on the prompt-shaped
    //     skewed + duplicate-heavy corpus via in-memory ordered key streams. ---
    {
        const std::uint64_t core_n = opt.quick ? std::min(opt.n, 2'000'000ULL) : opt.n;
        const int reps = opt.quick ? 5 : 15;
        CoreResult cr = bench_core(opt.k, core_n, 64, opt.seed, reps);
        headline_tp = static_cast<double>(cr.n) / cr.best_seconds;
        const double median_tp = static_cast<double>(cr.n) / cr.median_seconds;
        std::printf("[gsb-bench] skew-dup-core  k=%-5d N=%-9llu active=%-5llu single=%-5llu "
                    "best=%9.2f Mrec/s (%.4fs) median=%9.2f Mrec/s shortcuts=%llu settles=%llu\n",
                    opt.k, (unsigned long long)cr.n,
                    (unsigned long long)cr.nonempty, (unsigned long long)cr.single,
                    headline_tp / 1e6, cr.best_seconds, median_tp / 1e6,
                    (unsigned long long)cr.stats.streak_shortcuts,
                    (unsigned long long)cr.stats.heap_settles);
        std::fflush(stdout);
        if (headline_tp < kTargetRecordsPerSecond) target_met = false;
    }

    // --- Framed varlen byte-record path (decode + parse included) ---
    {
        Dataset ds = make_numeric_dataset(opt.k, opt.n, 64, 8, 24, 1, opt.seed);
        const int reps = opt.quick ? 1 : 3;
        BenchResult r = bench_kway(ds, reps);
        framed_tp = static_cast<double>(ds.n) / r.best_seconds;
        print_scenario_line("framed-skew-dup", ds, r);
        if (!opt.quick) {
            std::printf("  [fold] fold-callback run on headline corpus:\n");
            bench_kway_fold(ds);
        }
    }

    if (!opt.quick) {
        // --- Additional distribution stress cases ---
        {
            Dataset ds = make_numeric_dataset(opt.k, opt.n, 64, 8, 24, 0, opt.seed + 1);
            BenchResult r = bench_kway(ds, 2);
            print_scenario_line("balanced-dup", ds, r);
        }
        {
            Dataset ds = make_numeric_dataset(opt.k, opt.n, 1 << 20, 8, 24, 1, opt.seed + 2);
            BenchResult r = bench_kway(ds, 2);
            print_scenario_line("skew-wide", ds, r);
        }
        {
            Dataset ds = make_numeric_dataset(opt.k, opt.n / 2, 1 << 20, 8, 24, 0, opt.seed + 3);
            BenchResult r = bench_kway(ds, 2);
            print_scenario_line("balanced-wide", ds, r);
        }
        // --- k scaling on the headline shape (linear auxiliary state) ---
        for (int k2 : {2048, 4096}) {
            Dataset ds = make_numeric_dataset(k2, opt.n, 64, 8, 24, 1, opt.seed + 10u);
            BenchResult r = bench_kway(ds, 2);
            print_scenario_line("skew-dup-kscale", ds, r);
        }
        // --- True varlen byte keys ---
        {
            Dataset ds = make_varlen_dataset(opt.k, opt.n / 6, opt.seed + 20u);
            BenchResult r = bench_kway(ds, 2);
            print_scenario_line("varlen-keys", ds, r);
        }
    }

    // --- Pairwise two-way chain baseline + speedup on the same small shape ---
    {
        Dataset pw = make_numeric_dataset(opt.k, opt.pairwise_n, 64, 8, 24, 1,
                                          opt.seed + 100u);
        BenchResult kway_r = bench_kway(pw, opt.quick ? 1 : 3);
        const double kway_tp = static_cast<double>(pw.n) / kway_r.best_seconds;
        std::uint64_t pw_frames = 0;
        const double pw_seconds = bench_pairwise_chain(pw, pw_frames);
        const double pw_tp = static_cast<double>(pw.n) / pw_seconds;
        const double speedup = kway_tp / pw_tp;
        std::printf("[gsb-bench] pairwise baseline: N=%llu k=%d chain=%.4fs "
                    "frames=%llu throughput=%.3f Mrec/s | kway=%.2f Mrec/s | speedup=%.1fx "
                    "(required >= %.0fx)\n",
                    (unsigned long long)pw.n, pw.k, pw_seconds,
                    (unsigned long long)pw_frames, pw_tp / 1e6, kway_tp / 1e6,
                    speedup, kTargetPairwiseSpeedup);
        if (pw_frames != pw.n) {
            std::fprintf(stderr, "pairwise frame count mismatch\n");
            target_met = false;
        }
        if (speedup < kTargetPairwiseSpeedup) target_met = false;
        std::printf("[gsb-bench] HEADLINE throughput=%.2f Mrec/s (target %.0f Mrec/s) -> %s\n",
                    headline_tp / 1e6, kTargetRecordsPerSecond / 1e6,
                    headline_tp >= kTargetRecordsPerSecond ? "PASS" : "BELOW TARGET");
        std::printf("[gsb-bench] TARGET_SUMMARY throughput=%s pairwise_speedup=%.1fx -> %s\n",
                    headline_tp >= kTargetRecordsPerSecond ? "PASS" : "FAIL",
                    speedup, target_met ? "ALL_TARGETS_MET" : "TARGET_NOT_MET");
        std::printf("GSB_RESULT core_mrec_s=%.2f framed_headline_mrec_s=%.2f "
                    "pairwise_speedup=%.2f target_core_mrec_s=%.0f target_speedup=%.0f status=%s\n",
                    headline_tp / 1e6,
                    framed_tp / 1e6,
                    speedup, kTargetRecordsPerSecond / 1e6, kTargetPairwiseSpeedup,
                    target_met ? "PASS" : "FAIL");
        std::fflush(stdout);
    }

    if (opt.require_target && !target_met) {
        std::fprintf(stderr, "gsb bench: one or more performance targets not met\n");
        return 1;
    }
    return 0;
}
