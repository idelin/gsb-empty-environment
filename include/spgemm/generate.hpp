#pragma once

#include <cmath>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "spgemm/matrix.hpp"

namespace spgemm {

// Deterministic splitmix64 PRNG so every benchmark/test run is reproducible.
class SplitMix64 {
public:
    explicit SplitMix64(uint64_t seed = 0x9e3779b97f4a7c15ULL) : state_(seed) {}

    uint64_t next_u64() {
        uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }

    double uniform01() {
        return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
    }

    int64_t uniform_int(int64_t exclusive_upper) {
        if (exclusive_upper <= 0) return 0;
        return static_cast<int64_t>(next_u64() % static_cast<uint64_t>(exclusive_upper));
    }

private:
    uint64_t state_;
};

enum class ValueMode {
    UniformSigned,  // uniform double in [-1, 1]
    SmallInteger,   // integers in [-3, -1] U [1, 3]: exact products/sums, heavy cancellation
    Positive,       // uniform in [0.5, 1.5]
};

struct PowerLawGenOptions {
    dim_t rows = 1'000'000;
    dim_t cols = 800'000;
    int64_t target_nnz = 10'000'000;
    uint64_t seed = 20261209ULL;

    // Rank exponent beta for row-degree weights w_r = (r+1)^(-beta).
    // Larger beta => fewer non-empty rows and a smaller number of super-dense
    // head rows (extreme power-law skew).
    double row_rank_beta = 1.3;

    // Hard cap for a single row degree (column count cap also applies).
    int64_t max_row_degree = 400'000;

    // Fraction of rows left completely empty (the "massive all-empty rows"
    // part of a power-law online workload). The remaining head rows receive
    // the power-law rank degree allocation.
    double empty_fraction = 0.70;

    ValueMode value_mode = ValueMode::SmallInteger;
};

namespace detail {

template <class T>
T sample_value(SplitMix64& rng, ValueMode mode) {
    if constexpr (std::is_same_v<T, double>) {
        switch (mode) {
            case ValueMode::SmallInteger: {
                const int64_t magnitude = 1 + rng.uniform_int(3);  // 1..3
                const int64_t sign = rng.uniform_int(2) == 0 ? -1 : 1;
                return static_cast<T>(sign * magnitude);
            }
            case ValueMode::Positive:
                return static_cast<T>(0.5 + rng.uniform01());
            case ValueMode::UniformSigned:
            default:
                return static_cast<T>(2.0 * rng.uniform01() - 1.0);
        }
    } else {
        return static_cast<T>(rng.uniform01() * 2.0 - 1.0);
    }
}

}  // namespace detail

// Generate a CSR matrix whose ROW degrees follow a steep power-law rank
// distribution: a handful of head rows are super-dense while the vast majority
// of tail rows are completely empty. Column indices are sampled uniformly,
// which keeps the SpGEMM contraction work predictable while preserving the
// requested skew on the compressed row topology.
template <class T, class Alloc = std::allocator<T>>
CsrMatrix<T, Alloc> generate_power_law_csr(const PowerLawGenOptions& options) {
    if (options.rows <= 0 || options.cols <= 0 || options.target_nnz <= 0) {
        throw DimensionError("generate_power_law_csr: rows/cols/target_nnz must be positive");
    }
    if (options.rows > kIndexMax || options.cols > kIndexMax) {
        throw IndexOverflowError("generate_power_law_csr dimension exceeds int32_t");
    }

    SplitMix64 rng(options.seed);
    const dim_t rows = options.rows;
    const dim_t cols = options.cols;
    const int64_t row_cap = std::min<int64_t>(options.max_row_degree, cols);

    // Only the first `nonempty_rows` rank positions take part in the power-law
    // allocation; every tail row is guaranteed empty.
    dim_t nonempty_rows =
        static_cast<dim_t>(std::llround(rows * (1.0 - options.empty_fraction)));
    nonempty_rows = std::max<dim_t>(1, std::min<dim_t>(nonempty_rows, rows));

    std::vector<double> weight(static_cast<size_t>(nonempty_rows));
    double weight_sum = 0.0;
    for (dim_t r = 0; r < nonempty_rows; ++r) {
        const double rank = static_cast<double>(r) + 1.0;
        const double w = std::pow(rank, -options.row_rank_beta);
        weight[static_cast<size_t>(r)] = w;
        weight_sum += w;
    }

    std::vector<int64_t> degree(static_cast<size_t>(rows), 0);
    int64_t assigned = 0;
    std::vector<double> remainders(static_cast<size_t>(nonempty_rows));
    for (dim_t r = 0; r < nonempty_rows; ++r) {
        const double exact = static_cast<double>(options.target_nnz) *
                             weight[static_cast<size_t>(r)] / weight_sum;
        int64_t floor_value = static_cast<int64_t>(std::floor(exact));
        if (floor_value > row_cap) floor_value = row_cap;
        degree[static_cast<size_t>(r)] = floor_value;
        assigned += floor_value;
        remainders[static_cast<size_t>(r)] = exact - std::floor(exact);
    }

    // Fill the gap from fractional rounding and head-row cap overflow with
    // deterministic largest-remainder rounds. Only nonempty head rows are
    // touched; guaranteed-empty tail rows stay at degree zero.
    std::vector<size_t> order(static_cast<size_t>(nonempty_rows));
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t lhs, size_t rhs) {
        if (remainders[lhs] != remainders[rhs]) return remainders[lhs] > remainders[rhs];
        return lhs < rhs;
    });

    int64_t need = options.target_nnz - assigned;
    int64_t guard = 0;
    while (need > 0 && guard++ < options.target_nnz * 4 + 10000) {
        bool progressed = false;
        for (size_t idx : order) {
            if (need == 0) break;
            if (degree[idx] < row_cap) {
                ++degree[idx];
                --need;
                progressed = true;
            }
        }
        if (!progressed) break;
    }

    std::vector<Triplet<T>> triplets;
    triplets.reserve(static_cast<size_t>(assigned));
    for (dim_t r = 0; r < rows; ++r) {
        const int64_t row_degree = degree[static_cast<size_t>(r)];
        for (int64_t e = 0; e < row_degree; ++e) {
            const index_t column = static_cast<index_t>(rng.uniform_int(cols));
            triplets.push_back(Triplet<T>{static_cast<index_t>(r), column,
                                          detail::sample_value<T>(rng, options.value_mode)});
        }
    }
    return csr_from_triplets<T, Alloc>(rows, cols, std::move(triplets), true);
}

// Statistics about a generated matrix's degree skew (for reports/tests).
struct DegreeStats {
    int64_t rows = 0;
    int64_t nnz = 0;
    int64_t empty_rows = 0;
    int64_t nonempty_rows = 0;
    int64_t max_row_degree = 0;
    int64_t top10_row_nnz = 0;
    double mean_nonempty_degree = 0.0;
};

template <class T, class Alloc>
DegreeStats degree_statistics(const CsrMatrix<T, Alloc>& matrix) {
    DegreeStats stats;
    stats.rows = matrix.rows;
    stats.nnz = matrix.nnz();
    int64_t nonempty_sum = 0;
    std::vector<int64_t> degrees;
    degrees.reserve(static_cast<size_t>(std::min<dim_t>(matrix.rows, 100000)));
    for (dim_t r = 0; r < matrix.rows; ++r) {
        const int64_t d =
            static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r + 1)]) -
            static_cast<int64_t>(matrix.row_ptr[static_cast<size_t>(r)]);
        if (d == 0) {
            ++stats.empty_rows;
        } else {
            ++stats.nonempty_rows;
            nonempty_sum += d;
            stats.max_row_degree = std::max(stats.max_row_degree, d);
            degrees.push_back(d);
        }
    }
    std::sort(degrees.begin(), degrees.end(), std::greater<int64_t>());
    for (size_t i = 0; i < degrees.size() && i < 10; ++i) {
        stats.top10_row_nnz += degrees[i];
    }
    stats.mean_nonempty_degree = stats.nonempty_rows > 0
                                     ? static_cast<double>(nonempty_sum) /
                                           static_cast<double>(stats.nonempty_rows)
                                     : 0.0;
    return stats;
}

}  // namespace spgemm
