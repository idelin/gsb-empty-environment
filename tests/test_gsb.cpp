#include "scenes.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("CHECK FAILED: %s (%s:%d)\n", expression, file, line);
    }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

std::atomic<long long> g_allocationCalls{0};
bool g_countAllocations = false;

} // namespace

void* operator new(std::size_t size) {
    if (g_countAllocations) g_allocationCalls.fetch_add(1, std::memory_order_relaxed);
    void* pointer = std::malloc(size);
    if (pointer == nullptr) throw std::bad_alloc();
    return pointer;
}

void* operator new[](std::size_t size) {
    if (g_countAllocations) g_allocationCalls.fetch_add(1, std::memory_order_relaxed);
    void* pointer = std::malloc(size);
    if (pointer == nullptr) throw std::bad_alloc();
    return pointer;
}

void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }

using namespace gsb;
using namespace gsb_test;

static double maximumSampleError(const IntersectionResult& result) {
    double maximum = 0.0;
    for (const IntersectionCurve& curve : result.curves) {
        for (const CorrespondenceSample& sample : curve.samples) {
            maximum = std::max(maximum, sample.relativeError);
            CHECK(sample.point.finite());
            CHECK(std::isfinite(sample.uA) && std::isfinite(sample.vA) &&
                  std::isfinite(sample.uB) && std::isfinite(sample.vB));
        }
    }
    return maximum;
}

static void testInvalidInputs() {
    std::printf("[test] invalid inputs\n");
    auto expectInvalid = [](NurbsSurface a, NurbsSurface b, const char* label) {
        Workspace workspace;
        IntersectionResult result;
        IntersectionOptions options;
        options.meshResolutionU = options.meshResolutionV = 16;
        SolveStatus status = intersectSurfaces(a, b, options, workspace, result);
        CHECK(status == SolveStatus::InvalidInput);
        if (status != SolveStatus::InvalidInput) {
            std::printf("  %s unexpectedly accepted: %s\n", label, result.error.c_str());
        }
    };

    NurbsSurface validA = makeUnitPlane(2);
    NurbsSurface validB = makeUnitPlane(2, 1.0);

    NurbsSurface badDegree = validA;
    badDegree.degreeU = 0;
    expectInvalid(badDegree, validB, "degree zero");

    badDegree = validA;
    badDegree.degreeU = 6;
    expectInvalid(badDegree, validB, "degree six");

    NurbsSurface badKnots = validA;
    badKnots.knotsU[4] = 0.5;
    expectInvalid(badKnots, validB, "non-monotone knots");

    NurbsSurface badKnotLength = validA;
    badKnotLength.knotsU.pop_back();
    expectInvalid(badKnotLength, validB, "knot length");

    NurbsSurface zeroWeight = validA;
    zeroWeight.weights[0] = 0.0;
    expectInvalid(zeroWeight, validB, "zero weight");

    NurbsSurface negativeWeight = validA;
    negativeWeight.weights[0] = -2.0;
    expectInvalid(negativeWeight, validB, "negative weight");

    NurbsSurface nanWeight = validA;
    nanWeight.weights[0] = std::numeric_limits<double>::quiet_NaN();
    expectInvalid(nanWeight, validB, "NaN weight");

    NurbsSurface nanControl = validA;
    nanControl.controlPoints[0].x = std::numeric_limits<double>::quiet_NaN();
    expectInvalid(nanControl, validB, "NaN control");

    NurbsSurface badTrim = validA;
    badTrim.trimLoops.push_back(TrimLoop{{Vec2{0, 0}, Vec2{1, 0}}});
    expectInvalid(badTrim, validB, "bad trim");

    CHECK(validateSurface(makeHighOrderRationalPlane(false)).ok);
    CHECK(validateSurface(makeHighOrderRationalPlane(true)).ok);
}

static void testDisjointAndOverlap() {
    std::printf("[test] disjoint and exact overlap\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 48;
    Workspace workspace;
    IntersectionResult disjoint;
    SolveStatus disjointStatus =
        intersectSurfaces(makeUnitPlane(2, 0.0), makeUnitPlane(2, 2.0),
                         options, workspace, disjoint);
    CHECK(disjointStatus == SolveStatus::Ok);
    CHECK(disjoint.curves.empty());
    CHECK(disjoint.contacts.empty());

    NurbsSurface identical = makeRingSurface();
    Workspace overlapWorkspace;
    IntersectionResult overlap;
    SolveStatus overlapStatus =
        intersectSurfaces(identical, identical, options, overlapWorkspace, overlap);
    CHECK(overlapStatus == SolveStatus::Ok);
    CHECK(overlap.overlaps.size() == 1);
    CHECK(overlap.curves.size() == 1);
    CHECK(overlap.curves.front().closed);
    CHECK(overlap.curves.front().overlapBoundary);
    CHECK(overlap.nodes.size() == 1);
    CHECK(overlap.edges.size() == 1);
    CHECK(maximumSampleError(overlap) < 1.0e-12);
}

static void testGrazingLine() {
    std::printf("[test] grazing line\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 64;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeUnitPlane(1, 0.0),
                                           makeGrazingPlane(0.2), options,
                                           workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.size() == 1);
    CHECK(result.nodes.size() == 2);
    CHECK(result.edges.size() == 1);
    CHECK(maximumSampleError(result) < 1.0e-12);
    for (const auto& curve : result.curves) {
        for (const auto& sample : curve.samples) {
            CHECK(std::abs(sample.vA - 0.5) < 1.0e-8);
            CHECK(std::abs(sample.point.z) < 1.0e-10);
        }
    }
    int boundaryNodes = 0;
    for (const auto& node : result.nodes)
        if (node.kind == NodeKind::SurfaceBoundary) ++boundaryNodes;
    CHECK(boundaryNodes == 2);
}

static void testClosedRing() {
    std::printf("[test] closed internal ring\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 80;
    options.traceSpacingFactor = 0.004;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeUnitPlane(2), makeRingSurface(),
                                           options, workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.size() == 1);
    CHECK(result.curves.front().closed);
    CHECK(result.contacts.empty());
    CHECK(result.nodes.size() == 1);
    CHECK(result.edges.size() == 1);
    CHECK(result.edges.front().closedLoop);
    double radiusError = 0.0;
    for (const auto& curve : result.curves) {
        for (const auto& sample : curve.samples) {
            radiusError = std::max(radiusError,
                std::abs(std::hypot(sample.uA - 0.5, sample.vA - 0.5) - 0.20));
            CHECK(insideTrimDomain(makeUnitPlane(2), Vec2{sample.uA, sample.vA}));
        }
    }
    CHECK(radiusError < 1.0e-8);
    CHECK(maximumSampleError(result) < 1.0e-12);
}

static void testSaddleTopology() {
    std::printf("[test] saddle four-way topology\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 96;
    options.singularProbeDirections = 128;
    options.traceSpacingFactor = 0.003;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeUnitPlane(2), makeSaddleSurface(),
                                           options, workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.size() == 4);
    CHECK(result.edges.size() == 4);
    int saddles = 0, boundaries = 0;
    for (const TopologyNode& node : result.nodes) {
        if (node.kind == NodeKind::Saddle) {
            ++saddles;
            CHECK(node.incidentEdges.size() == 4);
            CHECK(std::hypot(node.uA - 0.5, node.vA - 0.5) < 1.0e-8);
        }
        if (node.kind == NodeKind::SurfaceBoundary) {
            ++boundaries;
            CHECK(node.incidentEdges.size() == 1);
        }
    }
    CHECK(saddles == 1);
    CHECK(boundaries == 4);
    CHECK(result.contacts.empty());
    CHECK(maximumSampleError(result) < 1.0e-12);
}

static void testIsolatedContact() {
    std::printf("[test] isolated tangential contact\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 96;
    options.singularProbeDirections = 128;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeUnitPlane(2), makeContactSurface(),
                                           options, workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.empty());
    CHECK(result.edges.empty());
    CHECK(result.contacts.size() == 1);
    if (!result.contacts.empty()) {
        const ContactPoint& contact = result.contacts.front();
        CHECK(contact.nodeId >= 0);
        CHECK(std::hypot(contact.point.x - 0.5, contact.point.y - 0.5) < 1.0e-9);
        CHECK(std::abs(contact.point.z) < 1.0e-12);
    }
}

static void testCuspTopology() {
    std::printf("[test] cusp turnaround\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 96;
    options.singularProbeDirections = 160;
    options.traceSpacingFactor = 0.003;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeUnitPlane(3), makeCuspSurface(),
                                           options, workspace, result);
    std::printf("  cusp result curves=%zu nodes=%zu edges=%zu contacts=%zu ms=%.2f\n",
                result.curves.size(), result.nodes.size(), result.edges.size(),
                result.contacts.size(), result.solveMilliseconds);
    for (const TopologyNode& node : result.nodes) {
        std::printf("  node %d %s degree=%zu uv=(%.9f,%.9f)\n", node.id,
                    nodeKindName(node.kind), node.incidentEdges.size(), node.uA, node.vA);
    }
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.size() == 2);
    int cusps = 0, boundaries = 0;
    for (const TopologyNode& node : result.nodes) {
        if (node.kind == NodeKind::Cusp) {
            ++cusps;
            CHECK(node.incidentEdges.size() == 2);
        }
        if (node.kind == NodeKind::SurfaceBoundary) ++boundaries;
    }
    CHECK(cusps == 1);
    CHECK(boundaries == 2);
    CHECK(maximumSampleError(result) < 1.0e-12);
}

static void testTrimmedHole() {
    std::printf("[test] multi-connected trim clipping\n");
    NurbsSurface a = makeUnitPlane(2);
    NurbsSurface b = makeRingSurface(0.20, 10.0, true);
    a.trimLoops = b.trimLoops;
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 96;
    options.traceSpacingFactor = 0.0035;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(a, b, options, workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(result.curves.size() == 1);
    CHECK(!result.curves.front().closed);
    int trimNodes = 0;
    for (const TopologyNode& node : result.nodes) {
        if (node.kind == NodeKind::TrimBoundary) {
            ++trimNodes;
            CHECK(node.incidentEdges.size() == 1);
        }
    }
    CHECK(trimNodes == 2);
    CHECK(result.edges.size() == 1);
    for (const IntersectionCurve& curve : result.curves) {
        for (const CorrespondenceSample& sample : curve.samples) {
            CHECK(insideTrimDomain(a, Vec2{sample.uA, sample.vA}));
            CHECK(insideTrimDomain(b, Vec2{sample.uB, sample.vB}));
        }
    }
    CHECK(maximumSampleError(result) < 1.0e-12);
}

static void testHighOrderRationalAndPole() {
    std::printf("[test] degree-five nonuniform repeated knots and 1e6 weights\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 48;
    Workspace workspace;
    IntersectionResult result;
    SolveStatus status = intersectSurfaces(makeHighOrderRationalPlane(false),
                                           makeHighOrderRationalPlane(true),
                                           options, workspace, result);
    CHECK(status == SolveStatus::Ok);
    CHECK(!result.curves.empty());
    CHECK(maximumSampleError(result) < 1.0e-12);
    std::printf("  high-order curves=%zu samples=%zu ms=%.2f\n",
                result.curves.size(),
                result.curves.empty() ? 0 : result.curves.front().samples.size(),
                result.solveMilliseconds);

    Workspace poleWorkspace;
    IntersectionResult poleResult;
    SolveStatus poleStatus = intersectSurfaces(makeUnitPlane(2), makePoleSurface(),
                                               options, poleWorkspace, poleResult);
    CHECK(poleStatus == SolveStatus::Ok);
    for (const auto& curve : poleResult.curves)
        for (const auto& sample : curve.samples) CHECK(sample.point.finite());
}

static void testSteadyAllocation() {
    std::printf("[test] steady reused-workspace zero allocation\n");
    IntersectionOptions options;
    options.meshResolutionU = options.meshResolutionV = 72;
    options.traceSpacingFactor = 0.004;
    Workspace workspace;
    IntersectionResult result;
    NurbsSurface allocationA = makeUnitPlane(2);
    NurbsSurface allocationB = makeRingSurface();
    for (int warmup = 0; warmup < 4; ++warmup) {
        SolveStatus status = intersectSurfaces(allocationA, allocationB,
                                             options, workspace, result);
        CHECK(status == SolveStatus::Ok);
    }
    g_allocationCalls.store(0, std::memory_order_relaxed);
    g_countAllocations = true;
    for (int iteration = 0; iteration < 20; ++iteration) {
        SolveStatus status = intersectSurfaces(allocationA, allocationB,
                                               options, workspace, result);
        CHECK(status == SolveStatus::Ok);
    }
    g_countAllocations = false;
    const long long allocations = g_allocationCalls.load(std::memory_order_relaxed);
    std::printf("  steady allocations during 20 solves: %lld\n", allocations);
    CHECK(allocations == 0);
}

int main() {
    testInvalidInputs();
    testDisjointAndOverlap();
    testGrazingLine();
    testClosedRing();
    testSaddleTopology();
    testIsolatedContact();
    testCuspTopology();
    testTrimmedHole();
    testHighOrderRationalAndPole();
    testSteadyAllocation();
    std::printf("\nGSB tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
