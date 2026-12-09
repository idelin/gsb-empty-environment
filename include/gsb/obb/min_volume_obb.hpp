#pragma once

#include <cstddef>
#include <string>
#include <vector>
#include <stdexcept>

namespace gsb::obb {

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;
    Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) {
    return Vec3{a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 operator-(const Vec3& a, const Vec3& b) {
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 operator*(const Vec3& a, double scale) {
    return Vec3{a.x * scale, a.y * scale, a.z * scale};
}

inline Vec3 operator*(double scale, const Vec3& a) {
    return a * scale;
}

struct OBB {
    // Orthonormal right-handed basis. axis[k] is the direction associated
    // with half_extent[k]; the box center is expressed in input coordinates.
    Vec3 axis[3] = {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}};
    Vec3 center{};
    double half_extent[3] = {0.0, 0.0, 0.0};
    double volume = 0.0;
};

struct Options {
    // Deterministic samples on every O'Rourke edge-pair rotation curve.
    // The best sampled cell is polished with a scalar golden-section search.
    int edge_grid_samples = 41;
    int curve_refinement_iterations = 72;
    int orientation_refinement_rounds = 3;

    // Relative geometric threshold used only to recognize exact/near-exact
    // plane and line degeneracies, including double rounding after an
    // orthonormal transform. The supported aspect ratio is at most 1e6, so
    // 1e-10 is four orders below the thinnest supported nondegenerate shell.
    double degeneracy_relative_tolerance = 1.0e-10;

    // Microscopic output pad, expressed as a fraction of the corresponding
    // projection span. It absorbs double rounding in containment checks and
    // changes volume by only a few units of 1e-13 relative.
    double containment_pad_fraction = 1.0e-13;

    bool enable_edge_pair_sweep = true;
    bool enable_local_refinement = true;
};

class OBBError : public std::runtime_error {
public:
    explicit OBBError(const char* message) : std::runtime_error(message) {}
    explicit OBBError(const std::string& message) : std::runtime_error(message) {}
};

// Computes the minimum-volume enclosing OBB for interleaved or strided
// triples. stride_doubles is the distance between successive x coordinates
// in units of double (3 for tightly packed xyz).
OBB solveMinimumVolumeOBB(const double* points,
                          std::size_t point_count,
                          std::size_t stride_doubles = 3,
                          const Options& options = Options{});

OBB solveMinimumVolumeOBB(const Vec3* points,
                         std::size_t point_count,
                         const Options& options = Options{});

OBB solveMinimumVolumeOBB(const std::vector<Vec3>& points,
                         const Options& options = Options{});

// Independent validation helpers used by tests and benchmarks.
struct ContainmentReport {
    double maximum_relative_violation = 0.0;
    double maximum_envelope_relative_violation = 0.0;
    double maximum_orthogonality_error = 0.0;
    double maximum_norm_error = 0.0;
    bool contained = false;
};

ContainmentReport validateOBB(const OBB& box,
                              const Vec3* points,
                              std::size_t point_count,
                              double tolerance = 1.0e-11);

}  // namespace gsb::obb
