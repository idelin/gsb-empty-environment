#pragma once

#include <memory>
#include <string>
#include <vector>

namespace gsb {

struct Point {
    double x = 0.0;
    double y = 0.0;

    Point() = default;
    constexpr Point(double x_, double y_) : x(x_), y(y_) {}
};

struct Polygon {
    std::vector<Point> vertices;
};

struct Domain {
    Polygon outer;
    std::vector<Polygon> holes;
};

struct Query {
    Point start;
    Point goal;
};

enum class PathStatus : int {
    kOk = 0,
    kInvalidInput = 1,
    kOutsideDomain = 2,
    kDisconnected = 3,
    kInternalError = 4
};

struct PathResult {
    PathStatus status = PathStatus::kInternalError;
    double length = 0.0;
    std::vector<Point> points;
    std::string message;

    bool ok() const noexcept { return status == PathStatus::kOk; }
};

struct PlannerOptions {
    bool verify_path = true;
    int max_triangle_search_nodes = 2'000'000;
    int exact_vertex_limit = 1'200;
};

const char* status_name(PathStatus status) noexcept;

class PathPlannerImpl;

class PathPlanner {
public:
    PathPlanner() = default;
    explicit PathPlanner(Domain domain, PlannerOptions options = {});
    ~PathPlanner();

    bool ready() const noexcept;
    const std::string& error() const noexcept;

    PathResult solve(const Point& start, const Point& goal) const;
    PathResult solve(const Query& query) const;
    std::vector<PathResult> solve_batch(const std::vector<Query>& queries) const;

    const Domain& domain() const noexcept;
    const PlannerOptions& options() const noexcept;

private:
    std::shared_ptr<PathPlannerImpl> impl_;
};

bool point_in_closed_domain(const Domain& domain, const Point& p);
double polyline_length(const std::vector<Point>& path);

}  // namespace gsb
