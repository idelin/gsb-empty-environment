#include "sparse_direct/sparse_direct.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::size_t peakResidentBytes() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
#if defined(__APPLE__)
    return static_cast<std::size_t>(usage.ru_maxrss);
#else
    return static_cast<std::size_t>(usage.ru_maxrss) * 1024U;
#endif
#else
    return 0;
#endif
}

sparsedirect::SparseMatrix makeCube(int nx, int ny, int nz, bool twentySeven) {
    const int n = nx * ny * nz;
    auto id = [nx, ny](int x, int y, int z) {
        return (z * ny + y) * nx + x;
    };
    std::vector<int> rows;
    std::vector<int> cols;
    std::vector<double> values;
    std::vector<double> diagonal(static_cast<std::size_t>(n), 2.0);
    rows.reserve(static_cast<std::size_t>(n) * 4);
    cols.reserve(static_cast<std::size_t>(n) * 4);
    values.reserve(static_cast<std::size_t>(n) * 4);

    const int forward[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int z = 0; z < nz; ++z) {
        for (int y = 0; y < ny; ++y) {
            for (int x = 0; x < nx; ++x) {
                const int node = id(x, y, z);
                for (const auto& direction : forward) {
                    const int xx = x + direction[0];
                    const int yy = y + direction[1];
                    const int zz = z + direction[2];
                    if (xx < nx && yy < ny && zz < nz) {
                        rows.push_back(node);
                        cols.push_back(id(xx, yy, zz));
                        values.push_back(-1.0);
                        diagonal[static_cast<std::size_t>(node)] += 1.0;
                        diagonal[static_cast<std::size_t>(
                            id(xx, yy, zz))] += 1.0;
                    }
                }
                if (twentySeven) {
                    const int offsets[13][3] = {
                        {1, 1, 0},   {1, -1, 0},  {1, 0, 1},   {1, 0, -1},
                        {0, 1, 1},   {0, 1, -1},  {1, 1, 1},   {1, 1, -1},
                        {1, -1, 1},  {1, -1, -1}, {0, 0, 1},   {0, 1, 0},
                        {1, 0, 0}};
                    for (const auto& offset : offsets) {
                        const int xx = x + offset[0];
                        const int yy = y + offset[1];
                        const int zz = z + offset[2];
                        if (xx >= 0 && xx < nx && yy >= 0 && yy < ny &&
                            zz >= 0 && zz < nz) {
                            const int other = id(xx, yy, zz);
                            if (node < other) {
                                rows.push_back(node);
                                cols.push_back(other);
                                values.push_back(-0.25);
                                diagonal[static_cast<std::size_t>(node)] +=
                                    0.25;
                                diagonal[static_cast<std::size_t>(other)] +=
                                    0.25;
                            }
                        }
                    }
                }
            }
        }
    }
    for (int node = 0; node < n; ++node) {
        rows.push_back(node);
        cols.push_back(node);
        values.push_back(diagonal[static_cast<std::size_t>(node)]);
    }
    return sparsedirect::SparseMatrix::fromTriplets(n, rows, cols, values);
}

double relativeResidual(const sparsedirect::SparseMatrix& matrix,
                        const std::vector<double>& x,
                        const std::vector<double>& rhs) {
    std::vector<long double> residual(rhs.size(), 0.0L);
    for (int row = 0; row < matrix.rows; ++row) {
        for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
             p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = matrix.col_ind[static_cast<std::size_t>(p)];
            const long double value =
                matrix.values[static_cast<std::size_t>(p)];
            if (row <= col) {
                residual[static_cast<std::size_t>(row)] +=
                    value *
                    static_cast<long double>(x[static_cast<std::size_t>(col)]);
                if (row != col) {
                    residual[static_cast<std::size_t>(col)] +=
                        value *
                        static_cast<long double>(x[static_cast<std::size_t>(row)]);
                }
            }
        }
    }
    long double r2 = 0.0L;
    long double b2 = 0.0L;
    for (std::size_t i = 0; i < rhs.size(); ++i) {
        const long double value = rhs[i] - residual[i];
        r2 += value * value;
        b2 += static_cast<long double>(rhs[i]) * rhs[i];
    }
    return static_cast<double>(std::sqrt(r2 / std::max(1.0L, b2)));
}

int parseDimension(const char* text, int fallback) {
    if (text == nullptr) {
        return fallback;
    }
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || value <= 0) {
        return fallback;
    }
    return static_cast<int>(value);
}

}  // namespace

int main(int argc, char** argv) {
    int nx = 50;
    int ny = 50;
    int nz = 60;
    int rhs_count = 4;
    int leaf_size = 128;
    bool twenty_seven = false;
    sparsedirect::Ordering ordering = sparsedirect::Ordering::NestedDissection;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--nx" && i + 1 < argc) {
            nx = parseDimension(argv[++i], nx);
        } else if (argument == "--ny" && i + 1 < argc) {
            ny = parseDimension(argv[++i], ny);
        } else if (argument == "--nz" && i + 1 < argc) {
            nz = parseDimension(argv[++i], nz);
        } else if (argument == "--rhs" && i + 1 < argc) {
            rhs_count = parseDimension(argv[++i], rhs_count);
        } else if (argument == "--leaf" && i + 1 < argc) {
            leaf_size = parseDimension(argv[++i], leaf_size);
        } else if (argument == "--natural") {
            ordering = sparsedirect::Ordering::Natural;
        } else if (argument == "--27") {
            twenty_seven = true;
        }
    }

    const int n = nx * ny * nz;
    std::cout << "order=" << n << " grid=" << nx << "x" << ny << "x" << nz
              << " stencil=" << (twenty_seven ? 27 : 7) << '\n';
    const Clock::time_point assembly_start = Clock::now();
    const sparsedirect::SparseMatrix matrix =
        makeCube(nx, ny, nz, twenty_seven);
    std::cout << "assembly_s=" << std::fixed << std::setprecision(6)
              << seconds(assembly_start) << " nnz=" << matrix.nonzeros()
              << '\n';

    std::vector<double> rhs(static_cast<std::size_t>(n) *
                            static_cast<std::size_t>(rhs_count));
    std::mt19937 generator(20261211);
    std::uniform_real_distribution<double> distribution(-1.0, 1.0);
    for (double& value : rhs) {
        value = distribution(generator);
    }

    sparsedirect::Options options;
    options.ordering = ordering;
    options.leaf_size = leaf_size;
    sparsedirect::SparseCholeskySolver solver(options);
    std::string error;

    Clock::time_point start = Clock::now();
    sparsedirect::Status status = solver.analyze(matrix, &error);
    const double analyze_seconds = seconds(start);
    if (status != sparsedirect::Status::Success) {
        std::cerr << "analyze failed: " << sparsedirect::status_message(status)
                  << " (" << error << ")\n";
        return 1;
    }

    start = Clock::now();
    status = solver.factorize(matrix, &error);
    const double factor_seconds = seconds(start);
    if (status != sparsedirect::Status::Success) {
        std::cerr << "factorize failed: "
                  << sparsedirect::status_message(status) << " (" << error
                  << ")\n";
        return 2;
    }

    std::vector<double> solution(static_cast<std::size_t>(n) *
                                 static_cast<std::size_t>(rhs_count));
    start = Clock::now();
    status = solver.solve(rhs, solution, rhs_count, &error);
    const double solve_seconds = seconds(start);
    if (status != sparsedirect::Status::Success) {
        std::cerr << "solve failed: " << sparsedirect::status_message(status)
                  << " (" << error << ")\n";
        return 3;
    }

    double worst_residual = 0.0;
    for (int k = 0; k < rhs_count; ++k) {
        std::vector<double> block_rhs(static_cast<std::size_t>(n));
        std::vector<double> block_solution(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            block_rhs[static_cast<std::size_t>(i)] =
                rhs[static_cast<std::size_t>(k * n + i)];
            block_solution[static_cast<std::size_t>(i)] =
                solution[static_cast<std::size_t>(k * n + i)];
        }
        worst_residual = std::max(
            worst_residual,
            relativeResidual(matrix, block_solution, block_rhs));
    }

    const sparsedirect::Statistics& statistics = solver.statistics();
    std::cout << "analyze_s=" << analyze_seconds
              << " factor_s=" << factor_seconds
              << " solve_s=" << solve_seconds << '\n';
    std::cout << "factor_nnz=" << statistics.factor_nonzeros
              << " factor_ops=" << statistics.factor_operations
              << " update_ops=" << statistics.update_operations
              << " dense_ops=" << statistics.dense_factor_operations
              << " factor_MiB="
              << static_cast<double>(statistics.factor_bytes) /
                     (1024.0 * 1024.0)
              << " peak_rss_MiB="
              << static_cast<double>(peakResidentBytes()) / (1024.0 * 1024.0)
              << '\n';
    std::cout << std::scientific << std::setprecision(3)
              << "max_relative_residual=" << worst_residual << '\n';
    return worst_residual <= 1.0e-11 ? 0 : 4;
}
