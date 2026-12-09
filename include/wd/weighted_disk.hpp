#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace wd {

inline constexpr double kVersion = 1.0;

struct Point {
    double x = 0.0;
    double y = 0.0;
    double weight = 1.0;
};

struct DiskResult {
    double center_x = 0.0;
    double center_y = 0.0;
    long double weight = 0.0L;
    std::uint64_t point_count = 0;
    std::size_t unique_count = 0;

    // Optional original indices, populated only when requested.
    std::vector<std::size_t> covered_indices;
};

struct SolveOptions {
    // Relative certificate tolerance for the branch-and-bound fast path.
    long double relative_tolerance = 1e-13L;

    // Exact angular sweep is used when the estimated pair-event workload is
    // at most this many ordered anchor/neighbour records.
    std::size_t exact_pair_budget = 20'000'000;

    // Number of unique compressed coordinates below which the exhaustive
    // angular-sweep candidate algorithm is always used.
    std::size_t exact_unique_limit = 4096;

    // Keep covered original indices in every result.
    bool keep_indices = false;

    // Deterministic tie policy: lexicographically smallest finite center.
    bool lexicographic_tie = true;
};

class InvalidInputError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

struct VerificationReport {
    bool valid = false;
    long double reported_weight = 0.0L;
    long double recomputed_weight = 0.0L;
    std::uint64_t reported_count = 0;
    std::uint64_t recomputed_count = 0;
    double max_excess = 0.0;
    std::size_t violating_index = static_cast<std::size_t>(-1);
};

// Validates all values.  Empty point sets are rejected.  Zero and positive
// weights are accepted; negative weights and non-finite coordinates/radii are
// rejected.  Radius zero returns the best exact duplicate coordinate.
std::vector<DiskResult> solve_radii(const std::vector<Point>& points,
                                     const std::vector<double>& radii,
                                     const SolveOptions& options = {});

std::vector<DiskResult> solve_radii(const Point* points, std::size_t point_count,
                                     const double* radii, std::size_t radius_count,
                                     const SolveOptions& options = {});

DiskResult solve_radius(const std::vector<Point>& points, double radius,
                        const SolveOptions& options = {});

// Reuses the compressed spatial index across many radius queries.  The point
// vector may be moved into the solver or retained by the caller; this class
// keeps its own copy when constructed from a vector reference.
class BatchSolver {
public:
    BatchSolver(const std::vector<Point>& points,
                const SolveOptions& options = {});
    ~BatchSolver();
    BatchSolver(BatchSolver&&) noexcept;
    BatchSolver& operator=(BatchSolver&&) noexcept;

    std::vector<DiskResult> solve(const std::vector<double>& radii) const;
    DiskResult solve(double radius) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Independent closed-disk verification in long double.  It returns the exact
// recompressed weight/count and the largest distance excess over R.
VerificationReport verify_disk(const std::vector<Point>& points, double radius,
                               double center_x, double center_y,
                               long double reported_weight,
                               std::uint64_t reported_count);

VerificationReport verify_disk(const Point* points, std::size_t point_count,
                               double radius, double center_x, double center_y,
                               long double reported_weight,
                               std::uint64_t reported_count);

// Human-readable deterministic diagnostic/benchmark entry point.
int run_self_tests();
int run_benchmark(int point_count, int radius_count, unsigned seed,
                   bool check = true);

}  // namespace wd
