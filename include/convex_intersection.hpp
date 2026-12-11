#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace polytope {

inline constexpr std::uint32_t kInvalidIndex =
    (std::numeric_limits<std::uint32_t>::max)();

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

// The closed half-space is { x in R^3 : normal . x <= offset }.
struct Halfspace {
    Vec3 normal{};
    double offset = 0.0;
};

enum class Status : int {
    Ok = 0,
    Empty = 1,
    Unbounded = 2,
    DegeneratePoint = 3,
    DegenerateSegment = 4,
    DegeneratePolygon = 5,

    InvalidZeroNormal = 10,
    InvalidNonFinite = 11,
    InvalidArgument = 12,
    NumericalFailure = 13,
};

struct Edge {
    std::uint32_t v0 = kInvalidIndex;
    std::uint32_t v1 = kInvalidIndex;
    std::uint32_t f0 = kInvalidIndex;
    std::uint32_t f1 = kInvalidIndex;
};

struct Face {
    // Counter-clockwise when viewed from outside, i.e. from the direction in
    // which normal points.  For a zero-volume polygon the two side choices are
    // equivalent and a deterministic side is selected.
    std::vector<std::uint32_t> vertices;
    Vec3 normal{};
    double offset = 0.0;
    std::uint32_t source_halfspace = kInvalidIndex;
    std::vector<std::uint32_t> edges;
};

struct Mesh {
    std::vector<Vec3> vertices;
    std::vector<Edge> edges;
    std::vector<Face> faces;
};

struct Options {
    // Absolute geometric tolerance after unit-normal normalization.  The
    // implementation also uses relative roundoff guards; this value is mainly
    // the threshold between a very thin solid and a lower-dimensional set.
    double epsilon = 1.0e-13;

    // Deterministic output is the default.  Disabling it is useful only when
    // profiling and lets implementation-specific insertion order survive.
    bool canonicalize = true;
};

struct Result {
    Status status = Status::NumericalFailure;
    int dimension = -1;
    bool bounded = false;

    // Volume for a bounded three-dimensional solid.  It is zero for empty and
    // lower-dimensional sets and positive infinity for unbounded sets.
    double volume = 0.0;
    // Surface area for a solid, area for a polygon, or length for a segment.
    double measure = 0.0;

    // A certified direction of recession when status == Unbounded.
    Vec3 recession_direction{};

    Mesh mesh;

    [[nodiscard]] bool ok() const noexcept { return status == Status::Ok; }
    [[nodiscard]] bool is_error() const noexcept {
        return static_cast<int>(status) >= 10;
    }
};

// Computes the exact-combinatorics intersection of closed half-spaces.
// Missing pointers are accepted only when count == 0.
[[nodiscard]] Result intersect(std::span<const Halfspace> halfspaces,
                               const Options& options = {});

[[nodiscard]] Result intersect(const double* normals_xyz, const double* offsets,
                               std::size_t count,
                               const Options& options = {});

[[nodiscard]] Result intersect(std::span<const double> normals_xyz,
                               std::span<const double> offsets,
                               const Options& options = {});

[[nodiscard]] const char* status_name(Status status) noexcept;

}  // namespace polytope
