#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace msum {

// A closed planar polygon loop.  The last vertex is implicitly connected to the
// first vertex; callers must not repeat the first vertex at the end.
struct Contour {
    std::vector<double> xs;
    std::vector<double> ys;

    void clear() noexcept {
        xs.clear();
        ys.clear();
    }
};

// A region is the non-zero winding fill of all its closed contours.  Input
// winding is repaired from containment parity, so outer shells, holes, and
// islands nested inside holes may be supplied in any orientation.
struct Region {
    std::vector<Contour> contours;

    void clear() noexcept { contours.clear(); }
};

// Convenience input form for the common one-shell / many-hole case.
struct Polygon {
    std::vector<double> outer_x;
    std::vector<double> outer_y;
    std::vector<Contour> holes;

    void clear() noexcept {
        outer_x.clear();
        outer_y.clear();
        holes.clear();
    }
};

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct ContourView {
    const double* xs = nullptr;
    const double* ys = nullptr;
    std::size_t size = 0;
};

struct RegionView {
    const ContourView* contours = nullptr;
    std::size_t count = 0;
};

struct PolygonView {
    ContourView outer{};
    const ContourView* holes = nullptr;
    std::size_t hole_count = 0;
};

enum class Status : std::uint8_t {
    ok = 0,
    invalid_argument,
    non_finite_input,
    self_intersection,
    internal_capacity_error,
    internal_error
};

const char* status_message(Status status) noexcept;

// One canonical output loop.  `hole` is true for clockwise loops at odd nesting
// depth.  `parent` is the containing loop index or kNoParent.  `component` is
// the index in Result::components for every loop belonging to that connected
// component (including islands nested inside its holes).
struct Loop {
    static constexpr std::size_t kNoParent = static_cast<std::size_t>(-1);

    std::vector<double> xs;
    std::vector<double> ys;
    bool hole = false;
    std::size_t depth = 0;
    std::size_t parent = kNoParent;
    std::size_t component = 0;

    void clear() noexcept {
        xs.clear();
        ys.clear();
        hole = false;
        depth = 0;
        parent = kNoParent;
        component = 0;
    }
};

// A connected component of the result's filled region.  `outer` indexes
// Result::loops.  `holes` lists the immediate hole loops of this shell;
// islands inside those holes are separate components and retain their own
// parent links through Loop::parent.
struct Component {
    std::size_t outer = 0;
    std::vector<std::size_t> holes;

    void clear() noexcept { holes.clear(); }
};

struct Result {
    std::vector<Loop> loops;
    std::vector<Component> components;
    double area = 0.0;
    double perimeter = 0.0;
    std::size_t convolution_segments = 0;

    void clear() noexcept {
        loops.clear();
        components.clear();
        area = 0.0;
        perimeter = 0.0;
        convolution_segments = 0;
    }
};

struct Capacity {
    std::size_t input_vertices = 0;
    std::size_t convolution_segments = 0;
    std::size_t intersection_points = 0;
    std::size_t arrangement_segments = 0;
    std::size_t output_vertices = 0;
    std::size_t output_loops = 0;
};

struct Stats {
    std::uint64_t workspace_expansions = 0;
    std::uint64_t convolution_segments = 0;
    std::uint64_t arrangement_segments = 0;
    std::uint64_t intersections = 0;
    std::uint64_t output_loops = 0;
};

struct Options {
    // Exact predicates are always used for orientation.  This tolerance only
    // welds intersection points that should denote the same algebraic point.
    // It is relative to the coordinate magnitude and defaults to a handful of
    // double ULPs.
    double weld_relative_epsilon = 0.0;
    bool validate_input = true;
    bool reject_self_intersections = true;
};

// Reusable engine.  One instance owns all temporary storage and is not safe
// for concurrent use; use one instance per thread.  Once warmed up, compute()
// performs no dynamic allocation as long as inputs/outputs do not exceed the
// retained high-water mark.  reserve() can establish that capacity up front.
class Solver {
public:
    Solver();
    explicit Solver(const Options& options);
    ~Solver();
    Solver(Solver&&) noexcept;
    Solver& operator=(Solver&&) noexcept;
    Solver(const Solver&) = delete;
    Solver& operator=(const Solver&) = delete;

    Status compute(const Region& a, const Region& b, Result& out);
    Status compute(const Polygon& a, const Polygon& b, Result& out);
    Status compute(const Region& a, const Polygon& b, Result& out);
    Status compute(const Polygon& a, const Region& b, Result& out);
    Status compute(const RegionView& a, const RegionView& b, Result& out);
    Status compute(const PolygonView& a, const PolygonView& b, Result& out);

    void reserve(const Capacity& capacity);
    void reset_workspace() noexcept;
    const Stats& stats() const noexcept;
    const Options& options() const noexcept;
    void set_options(const Options& options) noexcept;

private:
    class Impl;
    Impl* impl_;
};

} // namespace msum
