#include "freesurface/intersection.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

namespace {

using freesurface::BranchKind;
using freesurface::IntersectionResult;
using freesurface::NurbsSurface;
using freesurface::Vec3;

int failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,    \
                         __LINE__, #condition);                              \
            ++failures;                                                      \
        }                                                                    \
    } while (false)

NurbsSurface planeZ(double z) {
    return NurbsSurface(
        1, 1, {0.0, 0.0, 1.0, 1.0}, {0.0, 0.0, 1.0, 1.0},
        {{0.0, 0.0, z}, {0.0, 1.0, z}, {1.0, 0.0, z}, {1.0, 1.0, z}},
        {1.0, 1.0, 1.0, 1.0});
}

NurbsSurface planeX(double x) {
    return NurbsSurface(
        1, 1, {0.0, 0.0, 1.0, 1.0}, {0.0, 0.0, 1.0, 1.0},
        {{x, 0.0, 0.0}, {x, 0.0, 1.0}, {x, 1.0, 0.0}, {x, 1.0, 1.0}},
        {1.0, 1.0, 1.0, 1.0});
}

NurbsSurface planeXBox(double x,
                       double y0,
                       double y1,
                       double z0,
                       double z1) {
    return NurbsSurface(
        1, 1, {0.0, 0.0, 1.0, 1.0}, {0.0, 0.0, 1.0, 1.0},
        {{x, y0, z0}, {x, y0, z1}, {x, y1, z0}, {x, y1, z1}},
        {1.0, 1.0, 1.0, 1.0});
}

NurbsSurface paraboloid(double sign, double offset, double zScale = 1.0) {
    std::vector<Vec3> points;
    points.reserve(9);
    const double coordinates[3] = {-1.0, 0.0, 1.0};
    const double quadraticCoefficients[3] = {1.0, -1.0, 1.0};
    for (std::size_t i = 0; i < 3; ++i) {
        for (std::size_t j = 0; j < 3; ++j) {
            const double height =
                quadraticCoefficients[i] + quadraticCoefficients[j];
            points.push_back(
                {coordinates[i], coordinates[j],
                 offset + sign * zScale * height});
        }
    }
    return NurbsSurface(
        2, 2, {0.0, 0.0, 0.0, 1.0, 1.0, 1.0},
        {0.0, 0.0, 0.0, 1.0, 1.0, 1.0}, points,
        std::vector<double>(9, 1.0));
}

NurbsSurface degreeSevenPlane() {
    std::vector<double> knots(8, 0.0);
    knots.insert(knots.end(), 8, 1.0);
    std::vector<Vec3> points;
    std::vector<double> weights;
    points.reserve(64);
    weights.reserve(64);
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            points.push_back(
                {static_cast<double>(i) / 7.0,
                 static_cast<double>(j) / 7.0, 0.0});
            weights.push_back(0.4 + 0.13 * i + 0.07 * j +
                              0.02 * ((i * 3 + j * 5) % 7));
        }
    }
    return NurbsSurface(7, 7, knots, knots, points, weights);
}

NurbsSurface quadraticInteriorKnotPlane() {
    const double yValues[3] = {0.0, 0.5, 1.0};
    const double xValues[4] = {-1.0, 0.0, 0.5, 1.0};
    const double weightGrid[4][3] = {
        {1.0, 2.0, 1.0}, {0.5, 1.5, 1.1},
        {0.8, 1.2, 1.7}, {1.3, 0.9, 1.4}};
    std::vector<Vec3> points;
    std::vector<double> weights;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 3; ++j) {
            points.push_back({xValues[i], yValues[j], 0.0});
            weights.push_back(weightGrid[i][j]);
        }
    }
    return NurbsSurface(
        2, 2, {0.0, 0.0, 0.0, 0.5, 1.0, 1.0, 1.0},
        {0.0, 0.0, 0.0, 1.0, 1.0, 1.0},
        points, weights);
}

NurbsSurface quadrantPlane(double z) {
    return NurbsSurface(
        1, 1, {0.0, 0.0, 1.0, 1.0}, {0.0, 0.0, 1.0, 1.0},
        {{0.0, 0.0, z}, {0.0, 1.0, z}, {1.0, 0.0, z}, {1.0, 1.0, z}},
        {1.0, 1.0, 1.0, 1.0});
}

double binomial(int n, int k) {
    if (k < 0 || k > n) {
        return 0.0;
    }
    double value = 1.0;
    for (int i = 1; i <= k; ++i) {
        value *= static_cast<double>(n - i + 1) / static_cast<double>(i);
    }
    return value;
}

NurbsSurface twoLoopSurface() {
    double power[5][5] = {};
    power[0][0] = 2.5976;
    power[1][0] = -13.08;
    power[2][0] = 29.08;
    power[3][0] = -32.0;
    power[4][0] = 16.0;
    power[0][1] = -13.08;
    power[0][2] = 29.08;
    power[0][3] = -32.0;
    power[0][4] = 16.0;
    power[1][1] = 32.0;
    power[1][2] = -32.0;
    power[2][1] = -32.0;
    power[2][2] = 32.0;

    double conversion[5][5] = {};
    for (int i = 0; i < 5; ++i) {
        for (int k = 0; k <= i; ++k) {
            conversion[i][k] =
                binomial(i, k) / binomial(4, k);
        }
    }

    std::vector<Vec3> points;
    std::vector<double> weights(25, 1.0);
    points.reserve(25);
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 5; ++j) {
            double height = 0.0;
            for (int k = 0; k <= i; ++k) {
                for (int l = 0; l <= j; ++l) {
                    height += conversion[i][k] * conversion[j][l] *
                              power[k][l];
                }
            }
            points.push_back(
                {-1.0 + 0.5 * i, -1.0 + 0.5 * j, height});
        }
    }
    return NurbsSurface(
        4, 4, {0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0, 1.0},
        {0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0, 1.0},
        points, weights);
}

NurbsSurface saddleSurface() {
    return NurbsSurface(
        1, 1, {0.0, 0.0, 1.0, 1.0}, {0.0, 0.0, 1.0, 1.0},
        {{-1.0, -1.0, 1.0}, {-1.0, 1.0, -1.0},
         {1.0, -1.0, -1.0}, {1.0, 1.0, 1.0}},
        {1.0, 1.0, 1.0, 1.0});
}

NurbsSurface unclampedPlane() {
    return NurbsSurface(
        1, 1, {0.0, 1.0, 2.0, 3.0}, {0.0, 1.0, 2.0, 3.0},
        {{0.0, 0.0, 0.0}, {0.0, 1.0, 0.0},
         {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}},
        {1.0, 1.0, 1.0, 1.0});
}

void checkResiduals(const IntersectionResult& result) {
    for (const auto& branch : result.branches) {
        for (const auto& point : branch.points) {
            CHECK(point.residual < 1e-11);
        }
    }
}

void dump(const char* name, const IntersectionResult& result) {
    if (std::getenv("FSI_TEST_VERBOSE") == nullptr) {
        return;
    }
    std::fprintf(stderr,
                 "%s: ok=%d branches=%zu open=%zu closed=%zu singular=%zu "
                 "overlap=%zu samples=%zu max=%g complete=%d warnings=%zu\n",
                 name, result.ok ? 1 : 0, result.branches.size(),
                 result.topology.openBranchCount,
                 result.topology.closedLoopCount,
                 result.topology.singularContactCount,
                 result.topology.boundaryOverlapCount,
                 result.topology.sampleCount, result.topology.maxResidual,
                 result.topology.complete ? 1 : 0,
                 result.topology.warnings.size());
    for (const auto& branch : result.branches) {
        static int branchDump = 0;
        const bool detailed = branchDump++ < 3;
        std::fprintf(stderr,
                     "  kind=%d closed=%d points=%zu len=%g max=%g sb=%u "
                     "eb=%u\n",
                     static_cast<int>(branch.kind), branch.closed ? 1 : 0,
                     branch.points.size(), branch.length, branch.maxResidual,
                     branch.startBoundary, branch.endBoundary);
        if (detailed) {
            const std::size_t count =
                std::min<std::size_t>(branch.points.size(), 20u);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& point = branch.points[i];
                std::fprintf(stderr, "    p=(%.5g %.5g %.5g) A=(%.5g %.5g) B=(%.5g %.5g)\n",
                             point.point.x, point.point.y, point.point.z,
                             point.uvA.u, point.uvA.v, point.uvB.u,
                             point.uvB.v);
            }
        }
    }
}

void testPlanePlane() {
    const IntersectionResult result = freesurface::intersect(
        planeZ(0.0), planeX(0.5));
    CHECK(result.ok);
    dump("plane-plane", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::OpenBoundary);
        CHECK(!result.branches[0].closed);
        CHECK(result.branches[0].points.size() >= 2u);
        CHECK(result.branches[0].startBoundary != 0u);
        CHECK(result.branches[0].endBoundary != 0u);
    }
    checkResiduals(result);
}

void testDisjoint() {
    const IntersectionResult result =
        freesurface::intersect(planeZ(0.0), planeZ(0.25));
    CHECK(result.ok);
    CHECK(result.branches.empty());
    CHECK(result.topology.complete);
}

void testClosedLoop() {
    const IntersectionResult result =
        freesurface::intersect(paraboloid(1.0, 0.0),
                               paraboloid(1.0, 0.25, 0.0));
    CHECK(result.ok);
    dump("closed", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::ClosedInterior);
        CHECK(result.branches[0].closed);
    }
    checkResiduals(result);
}

void testOpenArc() {
    const IntersectionResult result =
        freesurface::intersect(paraboloid(1.0, 0.0), quadrantPlane(0.25));
    CHECK(result.ok);
    dump("open-arc", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::OpenBoundary);
        CHECK(!result.branches[0].closed);
        CHECK(result.branches[0].startBoundary != 0u);
        CHECK(result.branches[0].endBoundary != 0u);
    }
    checkResiduals(result);
}

void testHighDegreeRationalPlane() {
    const IntersectionResult result =
        freesurface::intersect(degreeSevenPlane(), planeX(0.5));
    CHECK(result.ok);
    dump("degree7", result);
    CHECK(result.branches.size() == 1u);
    checkResiduals(result);
}

void testInteriorKnots() {
    const IntersectionResult result =
        freesurface::intersect(quadraticInteriorKnotPlane(),
                               planeX(0.25));
    CHECK(result.ok);
    dump("interior-knot", result);
    CHECK(result.branches.size() == 1u);
    checkResiduals(result);
}

void testNestedLoops() {
    const NurbsSurface loopSurface = twoLoopSurface();
    const IntersectionResult result =
        freesurface::intersect(loopSurface, paraboloid(1.0, 0.0, 0.0));
    CHECK(result.ok);
    dump("two-loops", result);
    CHECK(result.branches.size() == 2u);
    CHECK(result.topology.closedLoopCount == 2u);
    for (const auto& branch : result.branches) {
        CHECK(branch.kind == BranchKind::ClosedInterior);
        CHECK(branch.closed);
    }
    checkResiduals(result);
}

void testCrossingBranches() {
    const IntersectionResult result =
        freesurface::intersect(saddleSurface(),
                               paraboloid(1.0, 0.0, 0.0));
    CHECK(result.ok);
    dump("crossing", result);
    CHECK(result.branches.size() == 2u);
    CHECK(result.topology.singularContactCount == 1u);
    CHECK(result.singularContacts.size() == 1u);
    checkResiduals(result);
}

void testUnclampedKnots() {
    const IntersectionResult result =
        freesurface::intersect(unclampedPlane(), planeX(0.5));
    CHECK(result.ok);
    dump("unclamped", result);
    CHECK(result.branches.size() == 1u);
    checkResiduals(result);
}

void testBoundaryToInterior() {
    const IntersectionResult result = freesurface::intersect(
        planeZ(0.0), planeXBox(0.0, -1.0, 2.0, -1.0, 1.0));
    CHECK(result.ok);
    dump("boundary-interior", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::OpenBoundary);
        CHECK(!result.branches[0].closed);
    }
    checkResiduals(result);
}

void testNearTangentLoop() {
    const IntersectionResult result =
        freesurface::intersect(paraboloid(1.0, 0.0),
                               paraboloid(-1.0, 0.001));
    CHECK(result.ok);
    dump("near-tangent", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::ClosedInterior);
        CHECK(result.branches[0].closed);
    }
    checkResiduals(result);
}

void testPartialBoundaryOverlap() {
    const IntersectionResult result = freesurface::intersect(
        planeZ(0.0), planeXBox(0.0, -0.5, 0.5, 0.0, 1.0));
    CHECK(result.ok);
    dump("partial-overlap", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::BoundaryOverlap);
        CHECK(std::abs(result.branches[0].length - 0.5) < 2e-4);
    }
    checkResiduals(result);
}

void testTangentPoint() {
    const IntersectionResult result =
        freesurface::intersect(paraboloid(1.0, 0.0),
                               paraboloid(-1.0, 0.0));
    CHECK(result.ok);
    dump("tangent", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::SingularContact);
    }
    CHECK(result.topology.singularContactCount == 1u);
    checkResiduals(result);
}

void testBoundaryOverlap() {
    NurbsSurface lower = planeZ(0.0);
    NurbsSurface wall = planeX(0.0);
    const IntersectionResult result = freesurface::intersect(lower, wall);
    CHECK(result.ok);
    dump("overlap", result);
    CHECK(result.branches.size() == 1u);
    if (!result.branches.empty()) {
        CHECK(result.branches[0].kind == BranchKind::BoundaryOverlap);
    }
    checkResiduals(result);
}

void testInvalidInputs() {
    NurbsSurface badKnots = planeZ(0.0);
    badKnots.knotsU[2] = -1.0;
    std::string error;
    CHECK(!badKnots.validate(&error));

    NurbsSurface badWeight = planeZ(0.0);
    badWeight.weights[0] = 0.0;
    CHECK(!badWeight.validate(&error));

    NurbsSurface badDimension = planeZ(0.0);
    badDimension.controlPoints.pop_back();
    CHECK(!badDimension.validate(&error));

    NurbsSurface badWeightCount = planeZ(0.0);
    badWeightCount.weights.pop_back();
    CHECK(!badWeightCount.validate(&error));

    NurbsSurface badDegree = planeZ(0.0);
    badDegree.degreeU = 8;
    CHECK(!badDegree.validate(&error));

    NurbsSurface nonFinite = planeZ(0.0);
    nonFinite.controlPoints[0].x =
        std::numeric_limits<double>::quiet_NaN();
    CHECK(!nonFinite.validate(&error));

    const IntersectionResult result =
        freesurface::intersect(badWeight, planeX(0.5));
    CHECK(!result.ok);
    CHECK(!result.error.empty());

    freesurface::IntersectionOptions invalidOptions;
    invalidOptions.geometryTolerance = -1.0;
    const IntersectionResult invalidOptionsResult =
        freesurface::intersect(planeZ(0.0), planeX(0.5), invalidOptions);
    CHECK(!invalidOptionsResult.ok);
}

}  // namespace

int main() {
    testPlanePlane();
    testDisjoint();
    testClosedLoop();
    testOpenArc();
    testHighDegreeRationalPlane();
    testInteriorKnots();
    testNestedLoops();
    testCrossingBranches();
    testUnclampedKnots();
    testBoundaryToInterior();
    testNearTangentLoop();
    testPartialBoundaryOverlap();
    testTangentPoint();
    testBoundaryOverlap();
    testInvalidInputs();
    if (failures == 0) {
        std::printf("all tests passed\n");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "%d test checks failed\n", failures);
    return EXIT_FAILURE;
}
