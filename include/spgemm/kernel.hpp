#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <thread>
#include <vector>

#include "spgemm/matrix.hpp"
#include "spgemm/sort.hpp"
#include "spgemm/stats.hpp"
#include "spgemm/transpose.hpp"

namespace spgemm {

namespace detail {

// Two-phase Gustavson-style CSR SpGEMM kernel.
//
// Phase 1 (symbolic): for every output row, stamp-mark the distinct columns
// reached through A(i,k) * B(k,j) and count them. The prefix sum gives the
// exact candidate capacity and the one-shot row_ptr of the result.
//
// Phase 2 (numeric): a direct-address accumulator (acc[j]) plus a per-row
// stamp array and a touched-column list accumulate products in canonical
// k-ascending order. Each row's touched columns are sorted so the emitted CSR
// row is column-sorted. Exact zeros are compacted out in place into the
// pre-sized output buffers; NaN/inf are retained.
//
// All engine-owned vectors are sized exactly once up front and are never
// grown with push_back/resize-up, hence zero heap reallocations during the
// compressed index construction.

template <class T, class Alloc>
SpGemmResult<CsrMatrix<T, Alloc>> spgemm_csr_impl(const CsrMatrix<T, Alloc>& a,
                                                   const CsrMatrix<T, Alloc>& b,
                                                   const SpGemmOptions& options) {
    using Matrix = CsrMatrix<T, Alloc>;
    using IndexAlloc = typename std::allocator_traits<Alloc>::template rebind_alloc<index_t>;

    validate_csr(a);
    validate_csr(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("SpGEMM dimension mismatch: A is " +
                                 std::to_string(a.rows) + "x" + std::to_string(a.cols) +
                                 " but B is " + std::to_string(b.rows) + "x" +
                                 std::to_string(b.cols) +
                                 " (requires A.cols == B.rows)");
    }

    const auto wall_start = now_tick();

    const dim_t rows_a = a.rows;
    const dim_t cols_b = b.cols;  // output columns S

    SpGemmStats stats;
    stats.rows_a = a.rows;
    stats.cols_a = a.cols;
    stats.rows_b = b.rows;
    stats.cols_b = b.cols;
    stats.nnz_a = a.nnz();
    stats.nnz_b = b.nnz();

    Matrix c;
    c.rows = rows_a;
    c.cols = cols_b;
    // One-shot sizing of the output offset array (single allocation, no growth).
    c.row_ptr.resize(static_cast<size_t>(rows_a) + 1);

    // Stamp array over output columns; -1 means untouched. Every row (symbolic
    // and numeric) gets a unique monotonic epoch, so stale stamps from the
    // symbolic phase can never be mistaken for first-touch in the numeric phase.
    std::vector<index_t, IndexAlloc> mark(static_cast<size_t>(cols_b), index_t{-1},
                                          IndexAlloc{});
    int64_t epoch = 0;
    int64_t product_visits = 0;
    int64_t max_row_candidates = 0;

    // ---------------- Phase 1: symbolic structure ----------------
    for (dim_t i = 0; i < rows_a; ++i) {
        const index_t stamp = checked_index(++epoch, "symbolic row epoch");
        int64_t candidate_count = 0;
        const int64_t a_begin =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
        const int64_t a_end =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
        for (int64_t pa = a_begin; pa < a_end; ++pa) {
            const index_t k = a.col[static_cast<size_t>(pa)];
            const int64_t b_begin =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
            const int64_t b_end =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
            for (int64_t pb = b_begin; pb < b_end; ++pb) {
                const index_t j = b.col[static_cast<size_t>(pb)];
                ++product_visits;
                const size_t j_index = static_cast<size_t>(j);
                if (mark[j_index] != stamp) {
                    mark[j_index] = stamp;
                    ++candidate_count;
                }
            }
        }
        c.row_ptr[static_cast<size_t>(i) + 1] =
            checked_index(candidate_count, "symbolic row candidate count");
        max_row_candidates = std::max(max_row_candidates, candidate_count);
    }

    int64_t candidate_capacity = 0;
    c.row_ptr[0] = 0;
    for (dim_t r = 1; r <= rows_a; ++r) {
        const int64_t count =
            static_cast<int64_t>(c.row_ptr[static_cast<size_t>(r)]);
        candidate_capacity =
            checked_add_counts(candidate_capacity, count, "symbolic prefix sum");
        c.row_ptr[static_cast<size_t>(r)] =
            checked_index(candidate_capacity, "symbolic row_ptr offset");
    }

    stats.product_visits = product_visits;
    stats.symbolic_candidates = candidate_capacity;
    const auto symbolic_end = now_tick();

    // ---------------- Phase 2: numeric accumulation ----------------
    // Output buffers are sized at the exact symbolic upper bound once; the
    // later down-sizing resize only changes size(), never capacity/allocation.
    c.col.resize(static_cast<size_t>(candidate_capacity));
    c.val.resize(static_cast<size_t>(candidate_capacity));

    // Direct-address accumulator and touched-column scratch, each one-shot.
    std::vector<T, Alloc> accumulator(static_cast<size_t>(cols_b), Alloc{});
    std::vector<index_t, IndexAlloc> touched(
        static_cast<size_t>(max_row_candidates), IndexAlloc{});
    // Radix-sort temporary for touched columns (one-shot, same capacity).
    std::vector<index_t, IndexAlloc> sort_temp(
        static_cast<size_t>(max_row_candidates), IndexAlloc{});

    int64_t write_position = 0;
    int64_t nan_outputs = 0;
    int64_t inf_outputs = 0;

    for (dim_t i = 0; i < rows_a; ++i) {
        const index_t stamp = checked_index(++epoch, "numeric row epoch");
        int64_t touched_count = 0;

        const int64_t a_begin =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
        const int64_t a_end =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
        for (int64_t pa = a_begin; pa < a_end; ++pa) {
            const index_t k = a.col[static_cast<size_t>(pa)];
            const T left = a.val[static_cast<size_t>(pa)];
            const int64_t b_begin =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
            const int64_t b_end =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
            for (int64_t pb = b_begin; pb < b_end; ++pb) {
                const index_t j = b.col[static_cast<size_t>(pb)];
                const T product = left * b.val[static_cast<size_t>(pb)];
                const size_t j_index = static_cast<size_t>(j);
                if (mark[j_index] != stamp) {
                    mark[j_index] = stamp;
                    accumulator[j_index] = product;
                    touched[static_cast<size_t>(touched_count)] = j;
                    ++touched_count;
                } else {
                    accumulator[j_index] = accumulator[j_index] + product;
                }
            }
        }

        // Canonical sorted column order for the emitted CSR row (hybrid
        // std::sort / radix sort; temp buffer is pre-sized to the row max).
        detail::sort_column_indices(
            touched.data(), sort_temp.data(), touched_count);

        // Compacted start offset of this output row (overwrites the symbolic
        // prefix entry for row i; row i+1 is still the untouched sym prefix).
        c.row_ptr[static_cast<size_t>(i)] =
            checked_index(write_position, "compact row start offset");

        for (int64_t t = 0; t < touched_count; ++t) {
            const index_t column = touched[static_cast<size_t>(t)];
            const T value = accumulator[static_cast<size_t>(column)];

            if (std::isnan(value)) {
                ++nan_outputs;
            } else if (std::isinf(value)) {
                ++inf_outputs;
            }

            // Exact zero (including +/-0 and cancellation to exactly zero) is
            // pruned. NaN/inf compare unequal to zero and are always emitted.
            if (options.prune_exact_zeros && value == T(0)) {
                continue;
            }

            c.col[static_cast<size_t>(write_position)] = column;
            c.val[static_cast<size_t>(write_position)] = value;
            ++write_position;
        }
    }

    c.row_ptr[static_cast<size_t>(rows_a)] =
        checked_index(write_position, "final compact nnz offset");

    // Shrink the logical size to the compacted nnz. A down-sizing resize never
    // reallocates; capacity stays exactly the one-shot symbolic allocation.
    c.col.resize(static_cast<size_t>(write_position));
    c.val.resize(static_cast<size_t>(write_position));

    const auto wall_end = now_tick();

    stats.output_nnz = write_position;
    stats.exact_zeros_removed =
        options.prune_exact_zeros ? candidate_capacity - write_position : 0;
    stats.nan_outputs = nan_outputs;
    stats.inf_outputs = inf_outputs;
    stats.aux_bytes_peak =
        static_cast<int64_t>(sizeof(index_t)) *
            (static_cast<int64_t>(mark.size()) +
             static_cast<int64_t>(touched.size()) +
             static_cast<int64_t>(sort_temp.size())) +
        static_cast<int64_t>(sizeof(T)) * static_cast<int64_t>(accumulator.size());
    stats.output_bytes = c.logical_bytes();
    stats.aux_ratio = stats.output_bytes > 0
                          ? static_cast<double>(stats.aux_bytes_peak) /
                                static_cast<double>(stats.output_bytes)
                          : 0.0;
    stats.output_buffer_allocations = 3;
    stats.output_buffer_reallocations = 0;
    stats.engine_buffer_allocations = 7;  // 3 output + mark/acc/touched/sort_temp
    stats.thread_count = 1;
    if (options.measure_time) {
        stats.symbolic_ms = elapsed_ms(wall_start, symbolic_end);
        stats.numeric_ms = elapsed_ms(symbolic_end, wall_end);
        stats.total_ms = elapsed_ms(wall_start, wall_end);
    }

    return SpGemmResult<Matrix>{std::move(c), stats};
}

// Row-parallel variant. Output rows are independent; dynamic atomic scheduling
// balances the extreme power-law skew (a few super-dense rows vs millions of
// empty ones). Each worker owns private stamp/accumulator/sort scratch sized
// once to its observed maximum row width. Numeric workers write each row's
// compacted entries into the exclusive symbolic region of that row; a final
// sequential memmove compaction produces the canonical compact CSR.
template <class T, class Alloc>
SpGemmResult<CsrMatrix<T, Alloc>> spgemm_csr_parallel_impl(
    const CsrMatrix<T, Alloc>& a, const CsrMatrix<T, Alloc>& b,
    const SpGemmOptions& options, int worker_count) {
    using Matrix = CsrMatrix<T, Alloc>;
    using IndexAlloc =
        typename std::allocator_traits<Alloc>::template rebind_alloc<index_t>;

    const auto wall_start = now_tick();
    const dim_t rows_a = a.rows;
    const dim_t cols_b = b.cols;

    SpGemmStats stats;
    stats.rows_a = a.rows;
    stats.cols_a = a.cols;
    stats.rows_b = b.rows;
    stats.cols_b = b.cols;
    stats.nnz_a = a.nnz();
    stats.nnz_b = b.nnz();
    stats.thread_count = worker_count;

    Matrix c;
    c.rows = rows_a;
    c.cols = cols_b;
    c.row_ptr.resize(static_cast<size_t>(rows_a) + 1);

    struct WorkerWorkspace {
        std::vector<index_t, IndexAlloc> mark;
        std::vector<T, Alloc> accumulator;
        std::vector<index_t, IndexAlloc> touched;
        std::vector<index_t, IndexAlloc> sort_temp;
        int64_t visits = 0;
        int64_t max_candidates = 0;
        int64_t nan_outputs = 0;
        int64_t inf_outputs = 0;
    };
    std::vector<WorkerWorkspace> workers(static_cast<size_t>(worker_count));
    for (WorkerWorkspace& worker : workers) {
        worker.mark.assign(static_cast<size_t>(cols_b), index_t{-1});
    }
    std::vector<std::exception_ptr> worker_errors(static_cast<size_t>(worker_count));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(worker_count));

    std::atomic<dim_t> row_cursor{0};
    for (int wid = 0; wid < worker_count; ++wid) {
        pool.emplace_back([&, wid]() {
            try {
                WorkerWorkspace& worker = workers[static_cast<size_t>(wid)];
                int64_t epoch = 0;
                int64_t local_visits = 0;
                int64_t local_max = 0;
                while (true) {
                    const dim_t i = row_cursor.fetch_add(1, std::memory_order_relaxed);
                    if (i >= rows_a) break;
                    const index_t stamp =
                        checked_index(++epoch, "parallel symbolic epoch");
                    int64_t candidate_count = 0;
                    const int64_t a_begin =
                        static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
                    const int64_t a_end =
                        static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
                    for (int64_t pa = a_begin; pa < a_end; ++pa) {
                        const index_t k = a.col[static_cast<size_t>(pa)];
                        const int64_t b_begin =
                            static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
                        const int64_t b_end =
                            static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
                        for (int64_t pb = b_begin; pb < b_end; ++pb) {
                            const index_t j = b.col[static_cast<size_t>(pb)];
                            ++local_visits;
                            if (worker.mark[static_cast<size_t>(j)] != stamp) {
                                worker.mark[static_cast<size_t>(j)] = stamp;
                                ++candidate_count;
                            }
                        }
                    }
                    c.row_ptr[static_cast<size_t>(i) + 1] =
                        checked_index(candidate_count, "parallel symbolic count");
                    local_max = std::max(local_max, candidate_count);
                }
                worker.visits = local_visits;
                worker.max_candidates = local_max;
            } catch (...) {
                worker_errors[static_cast<size_t>(wid)] = std::current_exception();
            }
        });
    }
    for (std::thread& thread : pool) thread.join();
    pool.clear();
    for (const std::exception_ptr& error : worker_errors) {
        if (error) std::rethrow_exception(error);
    }

    int64_t product_visits = 0;
    int64_t max_row_candidates = 0;
    for (const WorkerWorkspace& worker : workers) {
        product_visits += worker.visits;
        max_row_candidates = std::max(max_row_candidates, worker.max_candidates);
    }

    int64_t candidate_capacity = 0;
    c.row_ptr[0] = 0;
    for (dim_t r = 1; r <= rows_a; ++r) {
        const int64_t count =
            static_cast<int64_t>(c.row_ptr[static_cast<size_t>(r)]);
        candidate_capacity =
            checked_add_counts(candidate_capacity, count, "parallel prefix sum");
        c.row_ptr[static_cast<size_t>(r)] =
            checked_index(candidate_capacity, "parallel row_ptr offset");
    }
    stats.product_visits = product_visits;
    stats.symbolic_candidates = candidate_capacity;
    const auto symbolic_end = now_tick();

    c.col.resize(static_cast<size_t>(candidate_capacity));
    c.val.resize(static_cast<size_t>(candidate_capacity));
    std::vector<index_t, IndexAlloc> kept(static_cast<size_t>(rows_a), IndexAlloc{});

    for (WorkerWorkspace& worker : workers) {
        worker.accumulator.assign(static_cast<size_t>(cols_b), T{});
        // Phase 2 uses an independent row schedule, so each worker's row
        // scratch must be sized by the GLOBAL maximum row width, not the
        // maximum of the rows that worker happened to process in phase 1.
        worker.touched.assign(static_cast<size_t>(max_row_candidates), index_t{});
        worker.sort_temp.assign(static_cast<size_t>(max_row_candidates), index_t{});
    }

    std::atomic<dim_t> numeric_cursor{0};
    for (int wid = 0; wid < worker_count; ++wid) {
        pool.emplace_back([&, wid]() {
            try {
                WorkerWorkspace& worker = workers[static_cast<size_t>(wid)];
                int64_t epoch = rows_a;  // numeric stamps start at rows_a + 1
                int64_t nan_outputs = 0;
                int64_t inf_outputs = 0;
                while (true) {
                    const dim_t i =
                        numeric_cursor.fetch_add(1, std::memory_order_relaxed);
                    if (i >= rows_a) break;
                    const index_t stamp =
                        checked_index(++epoch, "parallel numeric epoch");
                    int64_t touched_count = 0;
                    const int64_t a_begin =
                        static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
                    const int64_t a_end =
                        static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
                    for (int64_t pa = a_begin; pa < a_end; ++pa) {
                        const index_t k = a.col[static_cast<size_t>(pa)];
                        const T left = a.val[static_cast<size_t>(pa)];
                        const int64_t b_begin =
                            static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
                        const int64_t b_end =
                            static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
                        for (int64_t pb = b_begin; pb < b_end; ++pb) {
                            const index_t j = b.col[static_cast<size_t>(pb)];
                            const T product =
                                left * b.val[static_cast<size_t>(pb)];
                            const size_t j_index = static_cast<size_t>(j);
                            if (worker.mark[j_index] != stamp) {
                                worker.mark[j_index] = stamp;
                                worker.accumulator[j_index] = product;
                                worker.touched[static_cast<size_t>(touched_count)] = j;
                                ++touched_count;
                            } else {
                                worker.accumulator[j_index] =
                                    worker.accumulator[j_index] + product;
                            }
                        }
                    }

                    sort_column_indices(worker.touched.data(), worker.sort_temp.data(),
                                        touched_count);

                    // Exclusive symbolic region of this row; compact at its start.
                    const int64_t symbolic_start =
                        static_cast<int64_t>(c.row_ptr[static_cast<size_t>(i)]);
                    int64_t kept_count = 0;
                    for (int64_t t = 0; t < touched_count; ++t) {
                        const index_t column =
                            worker.touched[static_cast<size_t>(t)];
                        const T value =
                            worker.accumulator[static_cast<size_t>(column)];
                        if (std::isnan(value)) {
                            ++nan_outputs;
                        } else if (std::isinf(value)) {
                            ++inf_outputs;
                        }
                        if (options.prune_exact_zeros && value == T(0)) continue;
                        c.col[static_cast<size_t>(symbolic_start + kept_count)] = column;
                        c.val[static_cast<size_t>(symbolic_start + kept_count)] = value;
                        ++kept_count;
                    }
                    kept[static_cast<size_t>(i)] =
                        checked_index(kept_count, "parallel kept count");
                }
                worker.nan_outputs = nan_outputs;
                worker.inf_outputs = inf_outputs;
            } catch (...) {
                worker_errors[static_cast<size_t>(wid)] = std::current_exception();
            }
        });
    }
    for (std::thread& thread : pool) thread.join();
    pool.clear();
    for (const std::exception_ptr& error : worker_errors) {
        if (error) std::rethrow_exception(error);
    }

    // Sequential canonical compaction from per-row symbolic regions.
    int64_t write_position = 0;
    for (dim_t i = 0; i < rows_a; ++i) {
        const int64_t symbolic_start =
            static_cast<int64_t>(c.row_ptr[static_cast<size_t>(i)]);
        const int64_t kept_count =
            static_cast<int64_t>(kept[static_cast<size_t>(i)]);
        c.row_ptr[static_cast<size_t>(i)] =
            checked_index(write_position, "parallel compact start");
        if (kept_count > 0 && write_position != symbolic_start) {
            std::memmove(c.col.data() + static_cast<size_t>(write_position),
                         c.col.data() + static_cast<size_t>(symbolic_start),
                         static_cast<size_t>(kept_count) * sizeof(index_t));
            std::memmove(c.val.data() + static_cast<size_t>(write_position),
                         c.val.data() + static_cast<size_t>(symbolic_start),
                         static_cast<size_t>(kept_count) * sizeof(T));
        }
        write_position += kept_count;
    }
    c.row_ptr[static_cast<size_t>(rows_a)] =
        checked_index(write_position, "parallel final nnz");
    c.col.resize(static_cast<size_t>(write_position));
    c.val.resize(static_cast<size_t>(write_position));

    const auto wall_end = now_tick();

    int64_t nan_total = 0;
    int64_t inf_total = 0;
    int64_t aux_bytes = static_cast<int64_t>(sizeof(index_t)) *
                        static_cast<int64_t>(kept.size());
    uint64_t engine_allocations = 4;  // 3 output buffers + kept counts
    for (const WorkerWorkspace& worker : workers) {
        nan_total += worker.nan_outputs;
        inf_total += worker.inf_outputs;
        aux_bytes +=
            static_cast<int64_t>(sizeof(index_t)) *
                (static_cast<int64_t>(worker.mark.size()) +
                 static_cast<int64_t>(worker.touched.size()) +
                 static_cast<int64_t>(worker.sort_temp.size())) +
            static_cast<int64_t>(sizeof(T)) *
                static_cast<int64_t>(worker.accumulator.size());
        engine_allocations += 4;  // mark, accumulator, touched, sort_temp
    }

    stats.output_nnz = write_position;
    stats.exact_zeros_removed =
        options.prune_exact_zeros ? candidate_capacity - write_position : 0;
    stats.nan_outputs = nan_total;
    stats.inf_outputs = inf_total;
    stats.aux_bytes_peak = aux_bytes;
    stats.output_bytes = c.logical_bytes();
    stats.aux_ratio = stats.output_bytes > 0
                          ? static_cast<double>(stats.aux_bytes_peak) /
                                static_cast<double>(stats.output_bytes)
                          : 0.0;
    stats.output_buffer_allocations = 3;
    stats.output_buffer_reallocations = 0;
    stats.engine_buffer_allocations = engine_allocations;
    if (options.measure_time) {
        stats.symbolic_ms = elapsed_ms(wall_start, symbolic_end);
        stats.numeric_ms = elapsed_ms(symbolic_end, wall_end);
        stats.total_ms = elapsed_ms(wall_start, wall_end);
    }
    return SpGemmResult<Matrix>{std::move(c), stats};
}

}  // namespace detail

inline int resolve_thread_count(const SpGemmOptions& options, dim_t rows) {
    int workers = options.threads;
    if (workers <= 0) {
        workers = static_cast<int>(std::thread::hardware_concurrency());
    }
    if (workers <= 0) workers = 1;
    if (static_cast<dim_t>(workers) > rows) {
        workers = static_cast<int>(rows);
    }
    return std::max(1, workers);
}

// Public CSR x CSR SpGEMM.
template <class T, class Alloc = std::allocator<T>>
SpGemmResult<CsrMatrix<T, Alloc>> spgemm_csr(const CsrMatrix<T, Alloc>& a,
                                             const CsrMatrix<T, Alloc>& b,
                                             const SpGemmOptions& options = {}) {
    validate_csr(a);
    validate_csr(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("SpGEMM dimension mismatch: A is " +
                                 std::to_string(a.rows) + "x" + std::to_string(a.cols) +
                                 " but B is " + std::to_string(b.rows) + "x" +
                                 std::to_string(b.cols) +
                                 " (requires A.cols == B.rows)");
    }
    const int workers = resolve_thread_count(options, a.rows);
    if (workers == 1) {
        return detail::spgemm_csr_impl(a, b, options);
    }
    return detail::spgemm_csr_parallel_impl(a, b, options, workers);
}

// CSC x CSC SpGEMM via the CSR dual: A*B = (B^T * A^T)^T. The heavy kernel
// runs on CSR; the dual transposes are O(nnz) array copies.
template <class T, class Alloc = std::allocator<T>>
SpGemmResult<CscMatrix<T, Alloc>> spgemm_csc(const CscMatrix<T, Alloc>& a,
                                            const CscMatrix<T, Alloc>& b,
                                            const SpGemmOptions& options = {}) {
    validate_csc(a);
    validate_csc(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("SpGEMM CSC dimension mismatch: A is " +
                                std::to_string(a.rows) + "x" + std::to_string(a.cols) +
                                " but B is " + std::to_string(b.rows) + "x" +
                                std::to_string(b.cols) +
                                " (requires A.cols == B.rows)");
    }

    CsrMatrix<T, Alloc> a_t = transpose(a);  // A^T as CSR (K x R)
    CsrMatrix<T, Alloc> b_t = transpose(b);  // B^T as CSR (S x K)
    SpGemmResult<CsrMatrix<T, Alloc>> transposed_product =
        spgemm_csr(b_t, a_t, options);  // B^T * A^T = (A * B)^T

    SpGemmResult<CscMatrix<T, Alloc>> result;
    result.matrix = transpose(transposed_product.matrix);  // C = A * B as CSC
    result.stats = transposed_product.stats;
    // Report the original CSC operand shapes, not the swapped dual shapes.
    result.stats.rows_a = a.rows;
    result.stats.cols_a = a.cols;
    result.stats.rows_b = b.rows;
    result.stats.cols_b = b.cols;
    result.stats.nnz_a = a.nnz();
    result.stats.nnz_b = b.nnz();
    result.stats.output_bytes = result.matrix.logical_bytes();
    result.stats.aux_ratio = result.stats.output_bytes > 0
                                 ? static_cast<double>(result.stats.aux_bytes_peak) /
                                       static_cast<double>(result.stats.output_bytes)
                                 : 0.0;
    return result;
}

// Mixed format: CSR A times CSC B (B is converted to same-orientation CSR).
template <class T, class Alloc = std::allocator<T>>
SpGemmResult<CsrMatrix<T, Alloc>> spgemm_csr_csc(const CsrMatrix<T, Alloc>& a,
                                                 const CscMatrix<T, Alloc>& b,
                                                 const SpGemmOptions& options = {}) {
    CsrMatrix<T, Alloc> b_csr = csc_to_csr(b);
    return spgemm_csr(a, b_csr, options);
}

// Mixed format: CSC A times CSR B (A is converted to same-orientation CSR).
template <class T, class Alloc = std::allocator<T>>
SpGemmResult<CsrMatrix<T, Alloc>> spgemm_csc_csr(const CscMatrix<T, Alloc>& a,
                                                 const CsrMatrix<T, Alloc>& b,
                                                 const SpGemmOptions& options = {}) {
    CsrMatrix<T, Alloc> a_csr = csc_to_csr(a);
    return spgemm_csr(a_csr, b, options);
}

}  // namespace spgemm
