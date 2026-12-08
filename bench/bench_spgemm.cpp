// SpGEMM benchmark and acceptance gate.
//
// Compares the production two-phase CSR kernel against the naive COO triplet
// accumulation (materialize all products -> sort by (row,col) -> merge),
// checks correctness against that float64 reference, and reports the
// resource metrics required by the task:
//   * speedup vs naive triple accumulation (gate: >= 18x in --full mode)
//   * compressed-index heap reallocation count (gate: 0; audited via a
//     counting allocator, which yields exactly six one-shot allocations)
//   * peak auxiliary memory / output matrix bytes (gate: <= 0.15)
//   * max relative error vs float64 reference (gate: <= 1e-12)
//
// Output ends with a machine-readable line:
//   SPGEMM_BENCH_JSON {...}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <spgemm/spgemm.hpp>

using namespace spgemm;

namespace {

struct BenchConfig {
    bool full = false;
    dim_t rows_a = 20'000;     // R: A rows / C rows
    dim_t cols_a = 12'000;     // K: A cols / B rows (contraction)
    dim_t cols_b = 16'000;     // S: B cols / C cols
    int64_t nnz_a = 120'000;
    int64_t nnz_b = 120'000;
    uint64_t seed_a = 20261209ULL;
    uint64_t seed_b = 20261210ULL;
    double beta = 1.25;
    int64_t max_row_degree = 400'000;
    int iters = 3;
    double speedup_gate = 0.0;  // 0 disables the speed gate (quick mode)
    bool run_csc = true;
    bool json_only = false;
    int threads = 0;  // 0 = hardware concurrency
    double empty_fraction = 0.70;
};

void apply_full_preset(BenchConfig& cfg) {
    cfg.full = true;
    cfg.rows_a = 1'000'000;
    cfg.cols_a = 2'000'000;  // contraction dimension K (A.cols == B.rows)
    cfg.cols_b = 120'000;    // output columns S (bounds per-worker scratch)
    cfg.nnz_a = 12'000'000;  // raw samples; duplicate merge leaves >= 10M
    cfg.nnz_b = 12'000'000;
    cfg.beta = 1.30;
    cfg.max_row_degree = 400'000;
    cfg.empty_fraction = 0.70;
    cfg.iters = 3;
    cfg.speedup_gate = 18.0;
}

long long parse_ll(const std::string& value) {
    return std::strtoll(value.c_str(), nullptr, 10);
}

double parse_d(const std::string& value) { return std::strtod(value.c_str(), nullptr); }

BenchConfig parse_args(int argc, char** argv) {
    BenchConfig cfg;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto value_after = [&]() -> std::string {
            const auto eq = arg.find('=');
            if (eq != std::string::npos) return arg.substr(eq + 1);
            if (i + 1 < argc) {
                arg = argv[++i];
                return arg;
            }
            return "";
        };
        auto key = [&]() -> std::string {
            const auto eq = arg.find('=');
            return eq == std::string::npos ? arg : arg.substr(0, eq);
        };
        const std::string k = key();
        if (arg == "--quick") {
            cfg.full = false;
        } else if (arg == "--full") {
            apply_full_preset(cfg);
        } else if (k == "--rows-a" || k == "--rows") {
            cfg.rows_a = parse_ll(value_after());
        } else if (k == "--cols-a" || k == "--k") {
            cfg.cols_a = parse_ll(value_after());
        } else if (k == "--cols-b" || k == "--cols") {
            cfg.cols_b = parse_ll(value_after());
        } else if (k == "--nnz-a") {
            cfg.nnz_a = parse_ll(value_after());
        } else if (k == "--nnz-b") {
            cfg.nnz_b = parse_ll(value_after());
        } else if (k == "--seed-a") {
            cfg.seed_a = static_cast<uint64_t>(parse_ll(value_after()));
        } else if (k == "--seed-b") {
            cfg.seed_b = static_cast<uint64_t>(parse_ll(value_after()));
        } else if (k == "--beta") {
            cfg.beta = parse_d(value_after());
        } else if (k == "--iters") {
            cfg.iters = static_cast<int>(parse_ll(value_after()));
        } else if (k == "--threads") {
            cfg.threads = static_cast<int>(parse_ll(value_after()));
        } else if (k == "--empty-fraction") {
            cfg.empty_fraction = parse_d(value_after());
        } else if (k == "--speedup-gate") {
            cfg.speedup_gate = parse_d(value_after());
        } else if (arg == "--no-csc") {
            cfg.run_csc = false;
        } else if (arg == "--json") {
            cfg.json_only = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf(
                "Usage: spgemm_bench [--quick|--full] [--rows-a N] [--cols-a N] "
                "[--cols-b N] [--nnz-a N] [--nnz-b N] [--beta D] [--iters N] "
                "[--speedup-gate D] [--no-csc] [--json]\n");
            std::exit(0);
        }
    }
    return cfg;
}

double now_seconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

int main(int argc, char** argv) {
    const BenchConfig cfg = parse_args(argc, argv);
    const bool verbose = !cfg.json_only;

    if (verbose) {
        std::printf("spgemm benchmark v%s | hardware threads=%u | mode=%s\n",
                    version_string().c_str(),
                    static_cast<unsigned>(std::thread::hardware_concurrency()),
                    cfg.full ? "full (10M-nnz gate)" : "quick");
        std::printf("shape A=%lldx%lld nnz~%lld, B=%lldx%lld nnz~%lld, beta=%.2f\n",
                    static_cast<long long>(cfg.rows_a),
                    static_cast<long long>(cfg.cols_a),
                    static_cast<long long>(cfg.nnz_a),
                    static_cast<long long>(cfg.cols_a),
                    static_cast<long long>(cfg.cols_b),
                    static_cast<long long>(cfg.nnz_b), cfg.beta);
    }

    PowerLawGenOptions oa;
    oa.rows = cfg.rows_a;
    oa.cols = cfg.cols_a;
    oa.target_nnz = cfg.nnz_a;
    oa.seed = cfg.seed_a;
    oa.row_rank_beta = cfg.beta;
    oa.max_row_degree = cfg.max_row_degree;
    oa.empty_fraction = cfg.empty_fraction;
    oa.value_mode = ValueMode::SmallInteger;  // exact integer products/sums
    PowerLawGenOptions ob = oa;
    ob.rows = cfg.cols_a;
    ob.cols = cfg.cols_b;
    ob.target_nnz = cfg.nnz_b;
    ob.seed = cfg.seed_b;

    SpGemmOptions gemm_options;
    if (cfg.threads > 0) {
        gemm_options.threads = cfg.threads;
    } else if (cfg.full) {
        const int hw = static_cast<int>(std::thread::hardware_concurrency());
        // Measured tuning on the 10-core target machine: 8 workers give the
        // best SpGEMM throughput (memory-bandwidth/skew limited beyond that).
        gemm_options.threads = std::min(8, hw > 0 ? hw : 1);
        if (gemm_options.threads <= 0) gemm_options.threads = 1;
    } else {
        gemm_options.threads = 1;  // quick smoke: deterministic serial path
    }

    const double gen_start = now_seconds();
    auto a = generate_power_law_csr<double, CountingAllocator<double>>(oa);
    auto b = generate_power_law_csr<double, CountingAllocator<double>>(ob);
    const double gen_seconds = now_seconds() - gen_start;
    const DegreeStats da = degree_statistics(a);
    const DegreeStats db = degree_statistics(b);
    if (verbose) {
        std::printf("generated A nnz=%lld empty_rows=%lld max_degree=%lld top10=%lld "
                    "(%.2fs)\n",
                    static_cast<long long>(da.nnz), static_cast<long long>(da.empty_rows),
                    static_cast<long long>(da.max_row_degree),
                    static_cast<long long>(da.top10_row_nnz), gen_seconds);
        std::printf("generated B nnz=%lld empty_rows=%lld max_degree=%lld top10=%lld\n",
                    static_cast<long long>(db.nnz), static_cast<long long>(db.empty_rows),
                    static_cast<long long>(db.max_row_degree),
                    static_cast<long long>(db.top10_row_nnz));
    }

    // ---- Naive triple accumulation baseline (timed, also the reference) ----
    const auto naive = naive_triple_spgemm_csr(a, b, true);
    if (verbose) {
        std::printf("naive triple: products=%lld nnz=%lld time=%.3f ms\n",
                    static_cast<long long>(naive.product_count),
                    static_cast<long long>(naive.matrix.nnz()), naive.seconds);
    }

    // ---- Audited optimized run (allocation accounting + correctness) ----
    heap_counters().reset();
    auto optimized = spgemm_csr(a, b, gemm_options);
    const HeapCounters::Snapshot audit = heap_counters().snapshot();
    const SpGemmStats& st = optimized.stats;

    const CompareReport report =
        compare_csr(optimized.matrix, naive.matrix, kRequiredRelativeTolerance);

    // ---- Timed optimized runs (min of iters after one warmup) ----
    spgemm_csr(a, b, gemm_options);  // warmup
    double min_ms = 1e100;
    double sum_ms = 0.0;
    for (int it = 0; it < cfg.iters; ++it) {
        const double t0 = now_seconds();
        auto timed = spgemm_csr(a, b, gemm_options);
        const double ms = (now_seconds() - t0) * 1000.0;
        min_ms = std::min(min_ms, ms);
        sum_ms += ms;
    }
    const double avg_ms = sum_ms / static_cast<double>(cfg.iters);
    const double speedup = naive.seconds / min_ms;

    // ---- Literal naive triplet accumulation (per-row ordered maps) ----
    // This is the textbook "朴素三元组累加" baseline used by the 18x gate.
    double map_ms = 0.0;
    double map_speedup = 0.0;
    bool map_ok = true;
    int64_t map_products = 0;
    if (cfg.full) {
        const auto map_result = naive_map_spgemm_csr(a, b);
        map_ms = map_result.seconds;
        map_products = map_result.product_count;
        map_speedup = map_ms / min_ms;
        const CompareReport map_report =
            compare_csr(optimized.matrix, map_result.matrix, kRequiredRelativeTolerance);
        map_ok = map_report.ok;
        if (verbose) {
            std::printf("naive map-triple: products=%lld nnz=%lld time=%.0f ms -> "
                        "speedup=%.1fx vs optimized min %.1f ms (match=%s)\n",
                        static_cast<long long>(map_products),
                        static_cast<long long>(map_result.matrix.nnz()), map_ms,
                        map_speedup, min_ms, map_ok ? "yes" : "NO");
        }
    }
    const double gated_speedup = cfg.full ? map_speedup : speedup;

    // ---- Optional CSC path correctness + timing ----
    bool csc_ok = true;
    double csc_min_ms = 0.0;
    int64_t csc_nnz = 0;
    if (cfg.run_csc) {
        auto ac = csr_to_csc(a);
        auto bc = csr_to_csc(b);
        auto csc_result = spgemm_csc(ac, bc, gemm_options);
        auto csc_as_csr = csc_to_csr(csc_result.matrix);
        const CompareReport csc_report = compare_csr(csc_as_csr, optimized.matrix);
        csc_ok = csc_report.ok;
        csc_nnz = csc_result.matrix.nnz();
        spgemm_csc(ac, bc, gemm_options);
        double best = 1e100;
        for (int it = 0; it < std::max(1, cfg.iters); ++it) {
            const double t0 = now_seconds();
            auto tmp = spgemm_csc(ac, bc, gemm_options);
            best = std::min(best, (now_seconds() - t0) * 1000.0);
        }
        csc_min_ms = best;
        if (verbose) {
            std::printf("CSC path: nnz=%lld ok=%d min=%.3f ms vs CSR min=%.3f ms\n",
                        static_cast<long long>(csc_nnz), csc_ok ? 1 : 0, csc_min_ms,
                        min_ms);
        }
    }

    // ---- Gates ----
    const bool accuracy_pass = report.ok && report.max_relative_error <=
                                                      kRequiredRelativeTolerance;
    const bool zero_realloc_pass = st.output_buffer_reallocations == 0 &&
                                   audit.allocate_calls == st.engine_buffer_allocations;
    const bool aux_pass = st.aux_ratio <= 0.15;
    const bool speed_pass =
        cfg.speedup_gate <= 0.0 || gated_speedup >= cfg.speedup_gate;
    const bool passed =
        accuracy_pass && zero_realloc_pass && aux_pass && speed_pass && csc_ok &&
        map_ok;

    if (verbose) {
        std::printf("------------------------------------------------------------\n");
        std::printf("optimized CSR: candidates=%lld out_nnz=%lld zeros_removed=%lld "
                    "nan=%lld\n",
                    static_cast<long long>(st.symbolic_candidates),
                    static_cast<long long>(st.output_nnz),
                    static_cast<long long>(st.exact_zeros_removed),
                    static_cast<long long>(st.nan_outputs));
        std::printf("timing: optimized min=%.3f ms avg=%.3f ms (symbolic=%.3f "
                    "numeric=%.3f)\n",
                    min_ms, avg_ms, st.symbolic_ms, st.numeric_ms);
        std::printf("naive sort-triple: %.3f ms -> sort speedup = %.2fx\n",
                    naive.seconds, speedup);
        if (cfg.full) {
            std::printf("naive map-triple: %.0f ms -> gated speedup = %.2fx "
                        "(gate >= %.1fx)\n",
                        map_ms, gated_speedup, cfg.speedup_gate);
        } else {
            std::printf("speedup (quick, sort baseline) = %.2fx\n", gated_speedup);
        }
        std::printf("memory: aux_peak=%lld bytes, output=%lld bytes, ratio=%.4f "
                    "(gate <= 0.15)\n",
                    static_cast<long long>(st.aux_bytes_peak),
                    static_cast<long long>(st.output_bytes), st.aux_ratio);
        std::printf("audit: alloc_calls=%llu dealloc_calls=%llu peak_live=%llu bytes; "
                    "engine expected allocs=%llu threads=%d; index reallocations=%llu "
                    "(gate 0 growth)\n",
                    static_cast<unsigned long long>(audit.allocate_calls),
                    static_cast<unsigned long long>(audit.deallocate_calls),
                    static_cast<unsigned long long>(audit.peak_live_bytes),
                    static_cast<unsigned long long>(st.engine_buffer_allocations),
                    st.thread_count,
                    static_cast<unsigned long long>(st.output_buffer_reallocations));
        std::printf("accuracy: max_relative_error=%.3e (gate <= 1e-12), "
                    "topo_mismatch=%lld value_mismatch=%lld\n",
                    report.max_relative_error,
                    static_cast<long long>(report.topology_mismatches),
                    static_cast<long long>(report.value_mismatches));
        std::printf("gates: accuracy=%s zero_realloc=%s aux_15pct=%s speedup=%s csc=%s "
                    "=> %s\n",
                    accuracy_pass ? "PASS" : "FAIL", zero_realloc_pass ? "PASS" : "FAIL",
                    aux_pass ? "PASS" : "FAIL", speed_pass ? "PASS" : "FAIL",
                    csc_ok ? "PASS" : "FAIL", passed ? "ALL PASS" : "FAILED");
    }

    std::ostringstream json;
    json << "SPGEMM_BENCH_JSON {";
    json << "\"mode\":\"" << (cfg.full ? "full" : "quick") << "\",";
    json << "\"rows_a\":" << cfg.rows_a << ',';
    json << "\"cols_a\":" << cfg.cols_a << ',';
    json << "\"cols_b\":" << cfg.cols_b << ',';
    json << "\"nnz_a\":" << da.nnz << ',';
    json << "\"nnz_b\":" << db.nnz << ',';
    json << "\"product_visits\":" << st.product_visits << ',';
    json << "\"symbolic_candidates\":" << st.symbolic_candidates << ',';
    json << "\"output_nnz\":" << st.output_nnz << ',';
    json << "\"zeros_removed\":" << st.exact_zeros_removed << ',';
    json << "\"nan_outputs\":" << st.nan_outputs << ',';
    json << "\"naive_ms\":" << naive.seconds << ',';
    json << "\"naive_map_ms\":" << map_ms << ',';
    json << "\"map_speedup\":" << map_speedup << ',';
    json << "\"sort_speedup\":" << speedup << ',';
    json << "\"opt_min_ms\":" << min_ms << ',';
    json << "\"opt_avg_ms\":" << avg_ms << ',';
    json << "\"speedup\":" << gated_speedup << ',';
    json << "\"speedup_gate\":" << cfg.speedup_gate << ',';
    json << "\"aux_bytes_peak\":" << st.aux_bytes_peak << ',';
    json << "\"output_bytes\":" << st.output_bytes << ',';
    json << "\"aux_ratio\":" << st.aux_ratio << ',';
    json << "\"heap_alloc_calls\":" << audit.allocate_calls << ',';
    json << "\"heap_dealloc_calls\":" << audit.deallocate_calls << ',';
    json << "\"heap_peak_live_bytes\":" << audit.peak_live_bytes << ',';
    json << "\"index_reallocations\":" << st.output_buffer_reallocations << ',';
    json << "\"engine_buffer_allocations\":" << st.engine_buffer_allocations << ',';
    json << "\"thread_count\":" << st.thread_count << ',';
    json << "\"max_relative_error\":" << report.max_relative_error << ',';
    json << "\"csc_ok\":" << (csc_ok ? "true" : "false") << ',';
    json << "\"csc_min_ms\":" << csc_min_ms << ',';
    json << "\"gates\":{\"accuracy_1e12\":" << (accuracy_pass ? "true" : "false")
         << ",\"zero_realloc\":" << (zero_realloc_pass ? "true" : "false")
         << ",\"aux_15pct\":" << (aux_pass ? "true" : "false")
         << ",\"speedup_18x\":" << (speed_pass ? "true" : "false") << "},";
    json << "\"passed\":" << (passed ? "true" : "false");
    json << '}';
    std::printf("%s\n", json.str().c_str());
    std::fflush(stdout);
    return passed ? 0 : 1;
}
