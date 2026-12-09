#include "gsb/generalized_eigensolver.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/resource.h>

using namespace gsb;
using clock_type = std::chrono::steady_clock;

static double elapsed_seconds(clock_type::time_point begin, clock_type::time_point end) {
    return std::chrono::duration<double>(end - begin).count();
}

static std::uint64_t current_rss_bytes() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

static SparseMatrix build_graph(int n, int width, bool contrast) {
    const std::vector<int> offsets = {1, 2, width, 2 * width, width - 1, width + 1, n / 2};
    SparseMatrix matrix;
    matrix.rows = matrix.cols = n;
    matrix.row_offsets.assign(n + 1, 0);
    matrix.column_indices.reserve(2'800'000);
    matrix.values.reserve(2'800'000);

    for (int row = 0; row < n; ++row) {
        matrix.row_offsets[row] = static_cast<int>(matrix.column_indices.size());
        matrix.column_indices.push_back(row);
        matrix.values.push_back(0.0);
        double diagonal_sum = 0.0;
        for (int distance : offsets) {
            const int candidates[2] = {row + distance, row - distance};
            for (int column : candidates) {
                if (column < 0 || column >= n) continue;
                const int low = std::min(row, column);
                const int region = std::min(9, low / 20000);
                const double weight = contrast ? std::pow(10.0, -static_cast<double>(region))
                                                 : 1.0;
                matrix.column_indices.push_back(column);
                matrix.values.push_back(-weight);
                diagonal_sum += weight;
            }
        }
        matrix.values[matrix.row_offsets[row]] = diagonal_sum;
    }
    matrix.row_offsets[n] = static_cast<int>(matrix.column_indices.size());
    return matrix;
}

static SparseMatrix build_diagonal_mass(int n) {
    SparseMatrix mass;
    mass.rows = mass.cols = n;
    mass.row_offsets.assign(n + 1, 0);
    for (int i = 0; i < n; ++i) {
        mass.row_offsets[i] = static_cast<int>(mass.column_indices.size());
        mass.column_indices.push_back(i);
        mass.values.push_back(1.0);
    }
    mass.row_offsets[n] = static_cast<int>(mass.column_indices.size());
    return mass;
}

static SparseMatrix build_fem_block_matrix(int n) {
    constexpr int block = 5;
    const int block_count = n / block;
    std::vector<std::vector<std::pair<int, double>>> rows(n);
    std::vector<double> diagonal(n, 0.0);

    auto add_symmetric_edge = [&](int row, int column, double weight) {
        rows[row].push_back({column, -weight});
        rows[column].push_back({row, -weight});
        diagonal[row] += weight;
        diagonal[column] += weight;
    };

    for (int b = 0; b < block_count; ++b) {
        const int base = b * block;
        for (int r = 0; r < block; ++r) {
            rows[base + r].push_back({base + r, 0.0});
            for (int c = r + 1; c < block; ++c) {
                add_symmetric_edge(base + r, base + c, 1.0);
            }
        }
    }

    for (int b = 0; b + 1 < block_count; ++b) {
        const int left = b * block;
        const int right = (b + 1) * block;
        for (int r = 0; r < block; ++r) {
            for (int c = 0; c < block; ++c) {
                if ((r == 0 && c == 4) || (r == 4 && c == 0)) continue;
                add_symmetric_edge(left + r, right + c, 1.0);
            }
        }
    }

    SparseMatrix matrix;
    matrix.rows = matrix.cols = n;
    matrix.row_offsets.assign(n + 1, 0);
    for (int row = 0; row < n; ++row) {
        matrix.row_offsets[row] = static_cast<int>(matrix.column_indices.size());
        for (auto [column, value] : rows[row]) {
            matrix.column_indices.push_back(column);
            matrix.values.push_back(value);
        }
        for (std::size_t entry = 0; entry < rows[row].size(); ++entry) {
            if (rows[row][entry].first == row) {
                matrix.values[matrix.row_offsets[row] + entry] = diagonal[row];
                break;
            }
        }
    }
    matrix.row_offsets[n] = static_cast<int>(matrix.column_indices.size());
    return matrix;
}

int main(int argc, char** argv) {
    setenv("VECLIB_MAXIMUM_THREADS", "1", 1);
    setenv("OMP_NUM_THREADS", "1", 1);

    const std::string scenario = argc > 1 ? argv[1] : "graph";
    const std::string backend = argc > 2 ? argv[2] : "direct";
    const int requested = argc > 3 ? std::atoi(argv[3]) : 32;
    const int max_iterations = argc > 4 ? std::atoi(argv[4]) : 60;
    const bool contrast = scenario == "contrast";
    const bool use_direct = backend != "iter";

    const int n = argc > 5 ? std::atoi(argv[5]) : 200000;
    const int width = 400;
    std::fprintf(stderr, "Building %s graph n=%d contrast=%d...\n",
                scenario.c_str(), n, static_cast<int>(contrast));
    auto build_begin = clock_type::now();
    SparseMatrix stiffness = scenario == "fem"
                                 ? build_fem_block_matrix(n)
                                 : build_graph(n, width, contrast);
    SparseMatrix mass = build_diagonal_mass(n);
    auto build_end = clock_type::now();
    const int nnz = static_cast<int>(stiffness.values.size());
    std::fprintf(stderr, "nnz=%d avg=%.2f build=%.4fs\n", nnz,
                static_cast<double>(nnz) / n, elapsed_seconds(build_begin, build_end));

    SolverOptions options;
    options.requested_eigenpairs = requested;
    options.block_size = 48;
    options.max_subspace_dimension = 160;
    options.max_iterations = max_iterations;
    options.residual_tolerance = 1.0e-12;
    options.orthogonality_tolerance = 1.0e-14;
    options.use_direct_shift = use_direct;
    options.strict_accuracy = true;

    auto solve_begin = clock_type::now();
    SolveResult result;
    try {
        result = solve_smallest_generalized(stiffness, mass, options);
    } catch (const std::exception& error) {
        auto solve_end = clock_type::now();
        std::fprintf(stderr, "SOLVER FAILED after %.4fs: %s\n",
                     elapsed_seconds(solve_begin, solve_end), error.what());
        return 2;
    }
    auto solve_end = clock_type::now();
    const double wall = elapsed_seconds(solve_begin, solve_end);

    std::printf("scenario=%s backend=%s k=%d nnz=%d\n",
                scenario.c_str(), backend.c_str(), requested, nnz);
    std::printf("wall_seconds=%.6f internal_seconds=%.6f iterations=%d subspace=%d direct=%d\n",
                wall, result.elapsed_seconds, result.iterations,
                result.subspace_dimension, static_cast<int>(result.used_direct_shift));
    std::printf("max_residual=%.6e max_orthogonality=%.6e peak_rss_bytes=%llu peak_rss_mib=%.1f\n",
                result.max_normalized_residual, result.max_mass_orthogonality,
                static_cast<unsigned long long>(current_rss_bytes()),
                current_rss_bytes() / (1024.0 * 1024.0));
    std::printf("first_eigenvalues:");
    for (int j = 0; j < std::min(requested, 12); ++j) {
        std::printf(" %.12g", result.eigenvalues[j]);
    }
    std::printf("\nworst_residuals:");
    int worst = 0;
    for (int j = 1; j < requested; ++j) {
        if (result.residual_norms[j] > result.residual_norms[worst]) worst = j;
    }
    std::printf(" j=%d metric=%.6e\n", worst, result.residual_norms[worst]);

    const bool accepted = result.max_normalized_residual < 1.0e-11 &&
                          result.max_mass_orthogonality < 1.0e-11 &&
                          result.eigenvalues.size() == static_cast<size_t>(requested);
    std::printf("contract=%s\n", accepted ? "PASS" : "FAIL");
    return accepted ? 0 : 1;
}
