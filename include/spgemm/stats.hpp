#pragma once

#include <chrono>
#include <cstdint>

namespace spgemm {

struct SpGemmOptions {
    // Drop accumulator entries whose exact IEEE-754 result compares equal to
    // zero (covers +0.0, -0.0 and exact positive/negative cancellation).
    // NaN and infinity are always retained because they are not exact zeros.
    bool prune_exact_zeros = true;

    // Collect per-phase wall-clock timings in SpGemmStats.
    bool measure_time = true;

    // Number of worker threads for row-parallel execution. 0 = auto
    // (std::thread::hardware_concurrency, clamped to the row count).
    // 1 selects the deterministic serial kernel.
    int threads = 0;
};

struct SpGemmStats {
    int64_t rows_a = 0;
    int64_t cols_a = 0;
    int64_t rows_b = 0;
    int64_t cols_b = 0;

    int64_t nnz_a = 0;
    int64_t nnz_b = 0;

    // Number of (A non-zero, B row entry) index visits = inner product-loop
    // iterations executed by each phase.
    int64_t product_visits = 0;

    // Exact number of distinct candidate output positions found by the
    // symbolic phase (the one-shot capacity of col/val before pruning).
    int64_t symbolic_candidates = 0;

    // Final compressed output size after exact-zero removal.
    int64_t output_nnz = 0;

    int64_t exact_zeros_removed = 0;
    int64_t nan_outputs = 0;
    int64_t inf_outputs = 0;

    // Peak bytes held by engine-owned auxiliary workspaces (mark + accumulator
    // + touched-column buffer), excluding the output matrix itself.
    int64_t aux_bytes_peak = 0;

    // Logical byte footprint of the returned output matrix.
    int64_t output_bytes = 0;

    // aux_bytes_peak / output_bytes.
    double aux_ratio = 0.0;

    // The compressed index/value containers are each sized exactly once and
    // never grow afterwards; these counters describe that construction.
    uint64_t output_buffer_allocations = 3;
    uint64_t output_buffer_reallocations = 0;

    // Total one-shot heap allocations performed by the engine through its
    // (possibly counting) allocator: 3 output buffers plus all scratch
    // buffers and per-worker workspaces. The audit test/bench compares the
    // counting allocator's call count against this value.
    uint64_t engine_buffer_allocations = 7;
    int thread_count = 1;

    double symbolic_ms = 0.0;
    double numeric_ms = 0.0;
    double total_ms = 0.0;
};

template <class Matrix>
struct SpGemmResult {
    Matrix matrix;
    SpGemmStats stats;
};

namespace detail {

inline std::chrono::steady_clock::time_point now_tick() {
    return std::chrono::steady_clock::now();
}

inline double elapsed_ms(std::chrono::steady_clock::time_point start,
                         std::chrono::steady_clock::time_point finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

}  // namespace detail

}  // namespace spgemm
