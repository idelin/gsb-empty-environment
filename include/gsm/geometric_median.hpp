#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gsm {

struct Point {
    double x = 0.0;
    double y = 0.0;
    double weight = 1.0;
};

enum class Status {
    Ok,
    EmptyInput,
    InvalidPoint,
    ZeroTotalWeight,
    NotConverged
};

struct Options {
    // Relative KKT/step targets in the normalized unit-coordinate system.
    double kkt_tolerance = 1.0e-13;
    double step_tolerance = 1.0e-13;
    int weiszfeld_steps = 2;
    int max_newton_iterations = 32;
    int max_line_search_trials = 7;
    double collinear_tolerance = 1.0e-12;
    bool detect_collinear = true;
    bool check_active_sample = true;
};

struct Result {
    double x = 0.0;
    double y = 0.0;
    double objective = 0.0;
    double kkt_residual = 0.0;
    int iterations = 0;
    Status status = Status::Ok;
    bool collinear = false;
    bool active_sample = false;
};

struct GroupView {
    std::span<const Point> points;
};

// Reusable, single-threaded solver.  Its largest allocation is retained for
// subsequent groups, so a batch does not repeatedly allocate working memory.
class GeometricMedianSolver {
public:
    GeometricMedianSolver() = default;
    explicit GeometricMedianSolver(std::size_t capacity);

    void reserve(std::size_t capacity);
    std::size_t working_memory_bytes() const noexcept;

    Result solve(std::span<const Point> points, const Options& options = {});

    std::vector<Result> solve_batch(std::span<const GroupView> groups,
                                    const Options& options = {});

    static double weighted_objective(std::span<const Point> points,
                                     double x, double y);

private:
    struct Node {
        double x;
        double y;
        double weight;
    };

    struct LineEntry {
        double projection;
        std::uint32_t index;
    };

    Result solve_collinear(std::span<const Point> points,
                           double origin_x, double origin_y,
                           double scale, double line_x, double line_y,
                           const Options& options);

    Result solve_general(std::span<const Point> points,
                         double origin_x, double origin_y,
                         double scale,
                         double centroid_x, double centroid_y,
                         const Options& options);

    bool active_optimum(double x, double y,
                        double tolerance,
                        double* residual) const;

    double evaluate_normalized(double x, double y) const;

    std::vector<Node> nodes_;
    std::vector<LineEntry> line_entries_;
};

Result geometric_median(std::span<const Point> points,
                        const Options& options = {});

std::vector<Result> solve_geometric_median_batch(
    std::span<const GroupView> groups,
    const Options& options = {});

const char* status_name(Status status);

}  // namespace gsm
