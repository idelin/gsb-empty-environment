#include "sparse_presolve/presolve.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

using namespace sparse_presolve;

namespace {

constexpr Index kRows = 100000;
constexpr Index kBlockSize = 512;
constexpr Index kBlocks = (kRows + kBlockSize - 1) / kBlockSize;
constexpr Index kChainCols = kBlocks * (kBlockSize + 1);
constexpr Index kDummyCols = 28;
constexpr Index kEmptyCols = 300000 - kChainCols - kDummyCols;
constexpr Index kCols = kChainCols + kDummyCols + kEmptyCols;
static_assert(kCols == 300000, "benchmark must have 300000 columns");

Model make_benchmark_model()
{
    std::vector<Index> rr;
    std::vector<Index> cc;
    std::vector<double> vv;
    rr.reserve(3000000);
    cc.reserve(3000000);
    vv.reserve(3000000);
    for (Index i = 0; i < kRows; ++i) {
        const Index block = i / kBlockSize;
        const Index local = i % kBlockSize;
        const Index base = block * (kBlockSize + 1);
        rr.push_back(i);
        cc.push_back(base + local);
        vv.push_back(1.0);
        rr.push_back(i);
        cc.push_back(base + local + 1);
        vv.push_back(-1.0);
        for (Index k = 0; k < kDummyCols; ++k) {
            rr.push_back(i);
            cc.push_back(kChainCols + k);
            const double scale = (k & 1) ? 1e12 : 1e-6;
            vv.push_back(scale * static_cast<double>((i + k) % 7 + 1));
        }
    }

    Model model;
    model.A = Matrix::from_triplets(kRows, kCols, rr, cc, vv);
    model.row_lower.assign(kRows, 0.0);
    model.row_upper.assign(kRows, 0.0);
    model.col_lower.assign(kCols, -kInf);
    model.col_upper.assign(kCols, kInf);
    model.objective.assign(kCols, 0.0);
    for (Index block = 0; block < kBlocks; ++block) {
        model.col_lower[block * (kBlockSize + 1)] = 0.0;
        model.col_upper[block * (kBlockSize + 1)] = 0.0;
    }
    for (Index k = 0; k < kDummyCols; ++k) {
        model.col_lower[kChainCols + k] = 0.0;
        model.col_upper[kChainCols + k] = 0.0;
    }
    for (Index j = kChainCols + kDummyCols; j < kCols; ++j) {
        model.col_lower[j] = 0.0;
        model.col_upper[j] = 1.0;
    }
    return model;
}

double peak_rss_mb()
{
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
    }
#else
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<double>(usage.ru_maxrss) / 1024.0;
    }
#endif
    return 0.0;
}

struct BaselineResult {
    std::size_t passes = 0;
    bool converged = false;
};

// Deliberately synchronous full-matrix baseline: each pass rebuilds every row
// and applies only the updates visible at the beginning of the pass.
BaselineResult naive_multi_round(const Model& model, std::size_t max_passes)
{
    struct Entry {
        Index col = 0;
        double value = 0.0;
    };
    std::vector<std::uint8_t> row_active(model.A.rows, 1);
    std::vector<std::uint8_t> col_active(model.A.cols, 1);
    std::vector<double> row_lo = model.row_lower;
    std::vector<double> row_hi = model.row_upper;
    std::vector<double> col_lo = model.col_lower;
    std::vector<double> col_hi = model.col_upper;

    // Initial fixed columns are applied with one full naive sweep.
    std::vector<std::uint8_t> newly_fixed(model.A.cols, 0);
    for (Index j = 0; j < model.A.cols; ++j) {
        if (col_lo[j] == col_hi[j]) {
            col_active[j] = 0;
            newly_fixed[j] = 1;
        }
    }
    for (Index i = 0; i < model.A.rows; ++i) {
        for (Offset p = model.A.row_ptr[i];
             p < model.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
            const Index j = model.A.col_ind[static_cast<std::size_t>(p)];
            if (newly_fixed[j]) {
                const double a = model.A.value[static_cast<std::size_t>(p)];
                row_lo[i] -= a * col_lo[j];
                row_hi[i] -= a * col_lo[j];
            }
        }
    }

    BaselineResult result;
    for (std::size_t pass = 0; pass < max_passes; ++pass) {
        result.passes = pass + 1;
        bool changed = false;
        std::vector<double> proposed_lo = col_lo;
        std::vector<double> proposed_hi = col_hi;
        std::vector<std::vector<Entry>> rows(model.A.rows);
        std::vector<std::uint32_t> col_count(model.A.cols, 0);
        for (Index i = 0; i < model.A.rows; ++i) {
            if (!row_active[i]) {
                continue;
            }
            rows[i].reserve(static_cast<std::size_t>(
                model.A.row_ptr[static_cast<std::size_t>(i) + 1] -
                model.A.row_ptr[i]));
            for (Offset p = model.A.row_ptr[i];
                 p < model.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
                const Index j = model.A.col_ind[static_cast<std::size_t>(p)];
                if (col_active[j]) {
                    rows[i].push_back(Entry{
                        j, model.A.value[static_cast<std::size_t>(p)]});
                    ++col_count[j];
                }
            }
            std::size_t active_entries = 0;
            const Entry* only = nullptr;
            for (const Entry& e : rows[i]) {
                if (col_active[e.col] && e.value != 0.0) {
                    ++active_entries;
                    only = &e;
                }
            }
            if (active_entries == 0) {
                row_active[i] = 0;
                changed = true;
            } else if (active_entries == 1) {
                const double a = only->value;
                const Index j = only->col;
                if (std::isfinite(row_lo[i])) {
                    const double candidate = row_lo[i] / a;
                    if (a > 0.0) {
                        proposed_lo[j] = std::max(proposed_lo[j], candidate);
                    } else {
                        proposed_hi[j] = std::min(proposed_hi[j], candidate);
                    }
                }
                if (std::isfinite(row_hi[i])) {
                    const double candidate = row_hi[i] / a;
                    if (a > 0.0) {
                        proposed_hi[j] = std::min(proposed_hi[j], candidate);
                    } else {
                        proposed_lo[j] = std::max(proposed_lo[j], candidate);
                    }
                }
                row_active[i] = 0;
                changed = true;
            } else if (std::isfinite(row_lo[i]) ||
                       std::isfinite(row_hi[i])) {
                double min_activity = 0.0;
                double max_activity = 0.0;
                bool min_inf = false;
                bool max_inf = false;
                for (const Entry& e : rows[i]) {
                    if (min_inf && max_inf) {
                        break;
                    }
                    if (e.value > 0.0) {
                        if (std::isfinite(col_lo[e.col])) {
                            min_activity += e.value * col_lo[e.col];
                        } else {
                            min_inf = true;
                        }
                        if (std::isfinite(col_hi[e.col])) {
                            max_activity += e.value * col_hi[e.col];
                        } else {
                            max_inf = true;
                        }
                    } else {
                        if (std::isfinite(col_hi[e.col])) {
                            min_activity += e.value * col_hi[e.col];
                        } else {
                            min_inf = true;
                        }
                        if (std::isfinite(col_lo[e.col])) {
                            max_activity += e.value * col_lo[e.col];
                        } else {
                            max_inf = true;
                        }
                    }
                }
                if ((!min_inf && std::isfinite(row_hi[i]) &&
                     min_activity > row_hi[i]) ||
                    (!max_inf && std::isfinite(row_lo[i]) &&
                     max_activity < row_lo[i])) {
                    row_active[i] = 0;
                    changed = true;
                } else if ((!min_inf || !std::isfinite(row_lo[i])) &&
                           (!max_inf || !std::isfinite(row_hi[i])) &&
                           (!std::isfinite(row_lo[i]) || min_activity >= row_lo[i]) &&
                           (!std::isfinite(row_hi[i]) || max_activity <= row_hi[i])) {
                    row_active[i] = 0;
                    changed = true;
                }
            }
        }
        for (Index j = 0; j < model.A.cols; ++j) {
            if (col_active[j] && col_count[j] == 0) {
                col_active[j] = 0;
                changed = true;
            }
        }
        std::fill(newly_fixed.begin(), newly_fixed.end(), 0);
        for (Index j = 0; j < model.A.cols; ++j) {
            if (!col_active[j]) {
                continue;
            }
            if (proposed_lo[j] != col_lo[j] || proposed_hi[j] != col_hi[j]) {
                col_lo[j] = proposed_lo[j];
                col_hi[j] = proposed_hi[j];
                if (col_lo[j] == col_hi[j]) {
                    col_active[j] = 0;
                    newly_fixed[j] = 1;
                }
                changed = true;
            }
        }
        for (Index i = 0; i < model.A.rows; ++i) {
            if (!row_active[i]) {
                continue;
            }
            for (const Entry& e : rows[i]) {
                if (newly_fixed[e.col]) {
                    row_lo[i] -= e.value * col_lo[e.col];
                    row_hi[i] -= e.value * col_lo[e.col];
                }
            }
        }
        if (!changed) {
            result.converged = true;
            break;
        }
    }
    return result;
}

}  // namespace

int main()
{
    std::printf("building model...\n");
    Model model = make_benchmark_model();
    std::printf("model rows=%u cols=%u nnz=%llu\n", model.A.rows, model.A.cols,
                static_cast<unsigned long long>(model.A.nnz()));

    Options options;
    options.max_passes = 64;
    const auto baseline_start = std::chrono::steady_clock::now();
    BaselineResult baseline = naive_multi_round(model, kBlockSize);
    const auto baseline_end = std::chrono::steady_clock::now();
    const double baseline_seconds =
        std::chrono::duration<double>(baseline_end - baseline_start).count();

    const auto presolve_start = std::chrono::steady_clock::now();
    Result result = presolve(model, options);
    const auto presolve_end = std::chrono::steady_clock::now();
    const double presolve_seconds =
        std::chrono::duration<double>(presolve_end - presolve_start).count();

    std::printf("status=%s output_rows=%llu output_cols=%llu output_nnz=%llu\n",
                to_string(result.status),
                static_cast<unsigned long long>(result.stats.output_rows),
                static_cast<unsigned long long>(result.stats.output_cols),
                static_cast<unsigned long long>(result.stats.output_nnz));
    std::printf("baseline_seconds=%.6f passes=%zu converged=%s\n",
                baseline_seconds, baseline.passes,
                baseline.converged ? "yes" : "no");
    std::printf("presolve_seconds=%.6f\n", presolve_seconds);
    std::printf("speedup=%.2fx peak_rss_mb=%.1f\n",
                presolve_seconds > 0.0 ? baseline_seconds / presolve_seconds
                                       : 0.0,
                peak_rss_mb());
    return result.status == Status::Optimal ? EXIT_SUCCESS : EXIT_FAILURE;
}
