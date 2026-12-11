#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace freesurface {

struct Vec2 {
    double u = 0.0;
    double v = 0.0;

    Vec2() = default;
    Vec2(double u_value, double v_value) : u(u_value), v(v_value) {}
};

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    Vec3() = default;
    Vec3(double x_value, double y_value, double z_value)
        : x(x_value), y(y_value), z(z_value) {}

    Vec3 operator+(const Vec3& rhs) const {
        return {x + rhs.x, y + rhs.y, z + rhs.z};
    }
    Vec3 operator-(const Vec3& rhs) const {
        return {x - rhs.x, y - rhs.y, z - rhs.z};
    }
    Vec3 operator*(double scalar) const {
        return {x * scalar, y * scalar, z * scalar};
    }
    Vec3 operator/(double scalar) const {
        return {x / scalar, y / scalar, z / scalar};
    }
    Vec3& operator+=(const Vec3& rhs) {
        x += rhs.x;
        y += rhs.y;
        z += rhs.z;
        return *this;
    }
};

double dot(const Vec3& a, const Vec3& b);
Vec3 cross(const Vec3& a, const Vec3& b);
double normSquared(const Vec3& value);
double norm(const Vec3& value);

struct SurfaceDerivatives {
    Vec3 point;
    Vec3 du;
    Vec3 dv;
};

// A tensor-product non-uniform rational B-spline surface.  Control points and
// weights are stored in u-major order: index(i, j) = i * countV() + j.
struct NurbsSurface {
    int degreeU = 0;
    int degreeV = 0;
    std::vector<double> knotsU;
    std::vector<double> knotsV;
    std::vector<Vec3> controlPoints;
    std::vector<double> weights;

    NurbsSurface() = default;
    NurbsSurface(int degree_u,
                 int degree_v,
                 std::vector<double> knot_vector_u,
                 std::vector<double> knot_vector_v,
                 std::vector<Vec3> control_points,
                 std::vector<double> control_weights);

    std::size_t countU() const;
    std::size_t countV() const;

    // Returns false and fills error for malformed knot vectors, non-positive or
    // non-finite weights, non-finite control points, or dimension mismatches.
    bool validate(std::string* error = nullptr) const;
    void validateOrThrow() const;

    // Valid only after validation.  Evaluation outside the knot domain clamps
    // to the domain boundary.
    Vec3 evaluate(double u, double v) const;
    SurfaceDerivatives evaluateDerivatives(double u, double v) const;
};

enum class BranchKind : std::uint8_t {
    OpenBoundary = 0,
    ClosedInterior = 1,
    SingularContact = 2,
    BoundaryOverlap = 3
};

// Bit mask identifying the parameter boundary containing a branch endpoint.
// The low four bits refer to the first surface and the high four to the second.
enum BoundarySide : unsigned {
    BoundaryNone = 0u,
    BoundaryAU0 = 1u << 0,
    BoundaryAU1 = 1u << 1,
    BoundaryAV0 = 1u << 2,
    BoundaryAV1 = 1u << 3,
    BoundaryBU0 = 1u << 4,
    BoundaryBU1 = 1u << 5,
    BoundaryBV0 = 1u << 6,
    BoundaryBV1 = 1u << 7
};

struct IntersectionPoint {
    Vec3 point;
    Vec2 uvA;
    Vec2 uvB;
    double residual = 0.0;
};

struct IntersectionBranch {
    BranchKind kind = BranchKind::OpenBoundary;
    bool closed = false;
    std::vector<IntersectionPoint> points;
    double length = 0.0;
    double maxResidual = 0.0;
    unsigned startBoundary = BoundaryNone;
    unsigned endBoundary = BoundaryNone;
};

struct SingularContact {
    Vec3 point;
    Vec2 uvA;
    Vec2 uvB;
    double residual = 0.0;
    Vec3 normalA;
    Vec3 normalB;
};

struct TopologyReport {
    std::size_t branchCount = 0;
    std::size_t openBranchCount = 0;
    std::size_t closedLoopCount = 0;
    std::size_t singularContactCount = 0;
    std::size_t boundaryOverlapCount = 0;
    std::size_t endpointCount = 0;
    std::size_t sampleCount = 0;
    double maxResidual = 0.0;
    bool complete = false;
    std::vector<std::string> warnings;
};

struct IntersectionOptions {
    // Maximum accepted Euclidean gap between the two evaluated surface points.
    double geometryTolerance = 1e-11;
    // Newton/tracing tolerance in normalized (four-dimensional) parameters.
    double parameterTolerance = 1e-12;
    // Target subdivision cell diagonal, expressed as a fraction of the joint
    // control-point bounding-box diagonal.
    double leafFraction = 0.005;
    int maxSubdivisionDepth = 28;
    std::size_t maxLeafCells = 400000;
    int newtonIterations = 100;
    int maxTraceSteps = 100000;
    std::size_t maxOutputSamples = 1200000;
    double traceStep = 0.008;
    double minTraceStep = 1e-7;
    double maxTraceStep = 0.02;
    double maxTangentAngleDegrees = 18.0;
    bool detectBoundaryOverlaps = true;
};

struct IntersectionResult {
    bool ok = true;
    std::string error;
    std::vector<IntersectionBranch> branches;
    std::vector<SingularContact> singularContacts;
    TopologyReport topology;

    bool hasIntersection() const { return !branches.empty(); }
};

// Computes all surface/surface intersection components.  Invalid input is
// returned through result.ok == false and result.error; no exception is thrown
// by this entry point.
IntersectionResult intersect(const NurbsSurface& surfaceA,
                             const NurbsSurface& surfaceB,
                             const IntersectionOptions& options = {});

}  // namespace freesurface
