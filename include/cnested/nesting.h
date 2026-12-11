// cnested - exact 2D nesting for line/arc sheet-metal and composite coil layouts.
// Pure C++20 standard library, no external dependencies.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cnested {

// Numeric type used throughout the engine. long double gives >= 64-bit
// mantissa on the target platforms, keeping geometric interference errors
// comfortably below the required 1e-11 bound.
using real = long double;

// 2D point / direction vector.
struct Vec2 {
    real x = 0;
    real y = 0;
    constexpr Vec2() = default;
    constexpr Vec2(real x_, real y_) : x(x_), y(y_) {}
};

// A closed boundary loop made of line segments and circular arcs.
// Consecutive curves share endpoints; the last curve ends at the start of
// the first. Every loop is a simple (non self-intersecting) closed curve.
struct Curve {
    // Start point.
    Vec2 a;
    // End point.
    Vec2 b;
    // Circle centre for an arc; ignored when is_arc == false.
    Vec2 center;
    // False => straight segment a->b.
    // True  => circular arc from a to b around `center` on the circle of
    //          radius |a-center|; sweep == true is counter-clockwise.
    bool is_arc = false;
    bool sweep = false;
};

struct Loop {
 std::vector<Curve> curves;
};

// A part is the material region of its outer loop minus every inner hole.
// Outer loops must enclose all holes; holes must be pairwise disjoint.
struct Part {
    std::string name;
    Loop outer;
    std::vector<Loop> holes;
    // Allowed discrete rotation angles in radians. The solver only ever
    // applies one of these values (plus translation).
    std::vector<real> allowed_rotations;
};

// Result placement for one part.
struct Placement {
    // Index into the input Part vector.
    std::size_t part_index = 0;
    // Applied rotation (one of the part's allowed values), radians.
    real rotation = 0;
    // Translation applied after rotation: world = R(rotation) * local + pos.
    Vec2 pos;
};

enum class Status : std::int32_t {
    Ok = 0,
    InvalidArgument = 1,
    // A loop self-intersects or is otherwise degenerate / not closed.
    SelfIntersectingOrInvalidLoop = 2,
    // A hole is not strictly inside its outer loop or holes overlap.
    InvalidHoleTopology = 3,
    // At least one part cannot fit inside the fixed strip width in any
    // allowed rotation, even with an infinitely long coil.
    DoesNotFitStripWidth = 4,
    // No allowed rotation supplied for a part.
    NoAllowedRotation = 5,
    // Numeric failure (geometry outside the representable/safe range).
    NumericFailure = 6,
};

struct NestingInput {
    // Fixed coil width along the y axis. The coil extends along +x.
    real strip_width = 0;
    // Minimum工艺 gap required between material regions and from material
    // to the strip edges.
    real clearance = 0;
    std::vector<Part> parts;
    // RNG seed for the multi-restart ordering heuristic (deterministic).
    std::uint64_t seed = 0x9E3779B97F4A7C15ull;
    // Number of ordering restarts. Higher => shorter coil, more CPU.
    int restarts = 6;
};

struct NestingResult {
    Status status = Status::Ok;
    std::vector<Placement> placements;
    // Total consumed coil length along x (0 when failed).
    real length = 0;
    // material_area / (length * strip_width), in [0,1].
    real utilization = 0;
    real material_area = 0;
};

// Human readable description of a status code.
const char* status_message(Status s) noexcept;

// Run the nesting solver. Never throws for geometric errors; returns a
// result with a non-Ok status instead.
NestingResult nest(const NestingInput& input);

}  // namespace cnested
