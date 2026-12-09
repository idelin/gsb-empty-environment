#include "gsb/gsb_boolean.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace gsb;

static int g_failures = 0;

const char* names(BooleanOp op);

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' << __LINE__ \
                      << '\n';                                                                   \
            ++g_failures;                                                                        \
        }                                                                                        \
    } while (0)

Mesh makeBox(double cx, double cy, double cz, double hx, double hy, double hz) {
    Mesh m;
    m.vertices = {
        {cx - hx, cy - hy, cz - hz}, {cx + hx, cy - hy, cz - hz},
        {cx + hx, cy + hy, cz - hz}, {cx - hx, cy + hy, cz - hz},
        {cx - hx, cy - hy, cz + hz}, {cx + hx, cy - hy, cz + hz},
        {cx + hx, cy + hy, cz + hz}, {cx - hx, cy + hy, cz + hz},
    };
    m.triangles = {
        {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
        {0, 5, 4}, {0, 1, 5}, {3, 6, 2}, {3, 7, 6},
        {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
    };
    return m;
}

void orientOutward(Mesh& mesh) {
    Metrics metrics = computeMetrics(mesh);
    if (metrics.volume < 0.0)
        for (auto& triangle : mesh.triangles) std::swap(triangle[1], triangle[2]);
}

Mesh makeSphere(double radius, int longitudeSegments, int latitudeSegments) {
    Mesh mesh;
    const double pi = std::acos(-1.0);
    mesh.vertices.push_back({0.0, 0.0, radius});
    int ringCount = latitudeSegments - 1;
    for (int ring = 1; ring <= ringCount; ++ring) {
        double theta = pi * ring / latitudeSegments;
        for (int segment = 0; segment < longitudeSegments; ++segment) {
            double phi = 2.0 * pi * segment / longitudeSegments;
            mesh.vertices.push_back({radius * std::sin(theta) * std::cos(phi),
                                     radius * std::sin(theta) * std::sin(phi),
                                     radius * std::cos(theta)});
        }
    }
    uint32_t south = uint32_t(mesh.vertices.size());
    mesh.vertices.push_back({0.0, 0.0, -radius});
    auto ringId = [&](int ring, int segment) -> uint32_t {
        return 1 + uint32_t((ring - 1) * longitudeSegments + (segment % longitudeSegments));
    };
    for (int segment = 0; segment < longitudeSegments; ++segment)
        mesh.triangles.push_back({0, ringId(1, segment), ringId(1, segment + 1)});
    for (int ring = 1; ring < ringCount; ++ring) {
        for (int segment = 0; segment < longitudeSegments; ++segment) {
            uint32_t upper = ringId(ring, segment);
            uint32_t upperNext = ringId(ring, segment + 1);
            uint32_t lower = ringId(ring + 1, segment);
            uint32_t lowerNext = ringId(ring + 1, segment + 1);
            mesh.triangles.push_back({upper, lower, lowerNext});
            mesh.triangles.push_back({upper, lowerNext, upperNext});
        }
    }
    for (int segment = 0; segment < longitudeSegments; ++segment)
        mesh.triangles.push_back({south, ringId(ringCount, segment + 1), ringId(ringCount, segment)});
    orientOutward(mesh);
    return mesh;
}

Mesh makeTorus(double majorRadius, double minorRadius, int majorSegments, int minorSegments) {
    Mesh mesh;
    const double pi = std::acos(-1.0);
    for (int i = 0; i < majorSegments; ++i) {
        double u = 2.0 * pi * i / majorSegments;
        for (int j = 0; j < minorSegments; ++j) {
            double v = 2.0 * pi * j / minorSegments;
            double radial = majorRadius + minorRadius * std::cos(v);
            mesh.vertices.push_back({radial * std::cos(u), radial * std::sin(u),
                                     minorRadius * std::sin(v)});
        }
    }
    auto id = [&](int i, int j) -> uint32_t {
        return uint32_t((i % majorSegments) * minorSegments + (j % minorSegments));
    };
    for (int i = 0; i < majorSegments; ++i) {
        for (int j = 0; j < minorSegments; ++j) {
            mesh.triangles.push_back({id(i, j), id(i + 1, j), id(i + 1, j + 1)});
            mesh.triangles.push_back({id(i, j), id(i + 1, j + 1), id(i, j + 1)});
        }
    }
    orientOutward(mesh);
    return mesh;
}

void appendMesh(Mesh& destination, const Mesh& source) {
    uint32_t offset = uint32_t(destination.vertices.size());
    destination.vertices.insert(destination.vertices.end(), source.vertices.begin(), source.vertices.end());
    for (auto triangle : source.triangles)
        destination.triangles.push_back({triangle[0] + offset, triangle[1] + offset, triangle[2] + offset});
}

bool isManifold(const Mesh& mesh, ValidationReport& report) {
    Status status = validateMesh(mesh, report, false);
    return status == Status::Ok && report.closed && report.manifoldEdges &&
           report.consistentOrientation && report.manifoldVertices && report.componentEuler;
}

double relativeVolumeError(double actual, double expected) {
    return std::abs(actual - expected) / std::max(1.0, std::abs(expected));
}

void runBoxIdentities() {
    BooleanEngine engine;
    Workspace workspace;
    Mesh disjointA = makeBox(-2, 0, 0, 1, 1, 1);
    Mesh disjointB = makeBox(2, 0, 0, 1, 1, 1);
    Mesh overlapA = makeBox(0, 0, 0, 2, 1, 1);
    Mesh overlapB = makeBox(1, 0, 0, 2, 1, 1);
    Mesh big = makeBox(0, 0, 0, 3, 3, 3);
    Mesh small = makeBox(0, 0, 0, 1, 1, 1);
    Mesh equal = makeBox(0, 0, 0, 1, 1, 1);

    struct Case {
        const char* name;
        const Mesh* a;
        const Mesh* b;
        double expectedUnion;
        double expectedIntersection;
        double expectedDifference;
    };
    Case cases[] = {
        {"disjoint", &disjointA, &disjointB, 16.0, 0.0, 8.0},
        {"overlap", &overlapA, &overlapB, 20.0, 12.0, 4.0},
        {"nested", &big, &small, 216.0, 8.0, 208.0},
        {"equal", &equal, &equal, 8.0, 8.0, 0.0},
    };
    for (const Case& testCase : cases) {
        Mesh outputs[3];
        Metrics metrics[3];
        BooleanOp operations[3] = {BooleanOp::Union, BooleanOp::Intersection, BooleanOp::Difference};
        double expected[3] = {testCase.expectedUnion, testCase.expectedIntersection,
                             testCase.expectedDifference};
        for (int op = 0; op < 3; ++op) {
            Status status = engine.execute(*testCase.a, *testCase.b, operations[op],
                                           outputs[op], metrics[op], &workspace);
            ValidationReport report;
            bool manifold = isManifold(outputs[op], report);
            std::cout << "box " << testCase.name << ' ' << names(operations[op])
                      << " status=" << statusName(status) << " manifold=" << manifold
                      << " volume=" << metrics[op].volume << " expected=" << expected[op]
                      << " V/F=" << outputs[op].vertices.size() << '/' << outputs[op].triangles.size()
                      << " components=" << report.components << '\n';
            CHECK(status == Status::Ok);
            CHECK(manifold);
            CHECK(relativeVolumeError(metrics[op].volume, expected[op]) < 1.0e-12);
        }
        double unionIntersectionSum = metrics[0].volume + metrics[1].volume;
        double inputSum = computeMetrics(*testCase.a).volume + computeMetrics(*testCase.b).volume;
        CHECK(relativeVolumeError(unionIntersectionSum, inputSum) < 1.0e-12);
        CHECK(relativeVolumeError(metrics[2].volume + metrics[1].volume,
                                  computeMetrics(*testCase.a).volume) < 1.0e-12);
    }
}

const char* names(BooleanOp op) {
    return op == BooleanOp::Union ? "union" : op == BooleanOp::Intersection ? "intersection" : "difference";
}

void runContactAndInvalidInputs() {
    Mesh faceA = makeBox(-1, 0, 0, 1, 1, 1);
    Mesh faceB = makeBox(1, 0, 0, 1, 1, 1);
    BooleanEngine engine;
    Workspace ws;
    Mesh out;
    Metrics metrics;
    CHECK(engine.execute(faceA, faceB, BooleanOp::Union, out, metrics, &ws) == Status::Ok);
    ValidationReport report;
    CHECK(isManifold(out, report));
    CHECK(relativeVolumeError(metrics.volume, 16.0) < 1.0e-12);

    CHECK(engine.execute(faceA, faceB, BooleanOp::Intersection, out, metrics, &ws) == Status::Ok);
    CHECK(out.triangles.empty());
    CHECK(metrics.volume == 0.0);

    CHECK(engine.execute(faceA, faceB, BooleanOp::Difference, out, metrics, &ws) == Status::Ok);
    CHECK(isManifold(out, report));
    CHECK(relativeVolumeError(metrics.volume, 8.0) < 1.0e-12);

    Mesh pointA = makeBox(-1, -1, -1, 1, 1, 1);
    Mesh pointB = makeBox(1, 1, 1, 1, 1, 1);
    CHECK(engine.execute(pointA, pointB, BooleanOp::Union, out, metrics, &ws) == Status::Ok);
    CHECK(isManifold(out, report));
    CHECK(report.components == 2);
    CHECK(relativeVolumeError(metrics.volume, 16.0) < 1.0e-12);

    Mesh nonFinite = makeBox(0, 0, 0, 1, 1, 1);
    nonFinite.vertices[0].x = std::numeric_limits<double>::infinity();
    CHECK(engine.execute(nonFinite, faceA, BooleanOp::Union, out, metrics, &ws) ==
          Status::NonFiniteCoordinate);

    Mesh badIndex = makeBox(0, 0, 0, 1, 1, 1);
    badIndex.triangles[0][0] = 999999;
    CHECK(engine.execute(badIndex, faceA, BooleanOp::Union, out, metrics, &ws) ==
          Status::InvalidArgument);

    Mesh openMesh = makeBox(0, 0, 0, 1, 1, 1);
    openMesh.triangles.erase(openMesh.triangles.begin() + 2);
    ValidationReport openReport;
    CHECK(validateMesh(openMesh, openReport, false) == Status::EdgeNotClosed);
    CHECK(engine.execute(openMesh, faceA, BooleanOp::Union, out, metrics, &ws) ==
          Status::EdgeNotClosed);

    Mesh nonManifold = makeBox(0, 0, 0, 1, 1, 1);
    nonManifold.triangles.push_back(nonManifold.triangles[0]);
    ValidationReport nmReport;
    CHECK(validateMesh(nonManifold, nmReport, false) == Status::NonManifoldEdge);

    Mesh reversed = makeBox(0, 0, 0, 1, 1, 1);
    std::swap(reversed.triangles[0][1], reversed.triangles[0][2]);
    ValidationReport orientReport;
    CHECK(validateMesh(reversed, orientReport, false) == Status::InconsistentOrientation);

    Mesh empty;
    CHECK(engine.execute(empty, empty, BooleanOp::Union, out, metrics, &ws) == Status::Ok);
    CHECK(out.triangles.empty());
}

void runCurvedAndGenusCases() {
    Mesh sphereA = makeSphere(1.0, 48, 24);
    Mesh sphereB = makeSphere(1.0, 48, 24);
    for (Vec3& vertex : sphereB.vertices) vertex.x += 0.7;
    BooleanEngine engine;
    Workspace ws;
    Mesh unionMesh, intersectionMesh;
    Metrics unionMetrics, intersectionMetrics;
    CHECK(engine.execute(sphereA, sphereB, BooleanOp::Union, unionMesh, unionMetrics, &ws) ==
          Status::Ok);
    ValidationReport report;
    CHECK(isManifold(unionMesh, report));
    CHECK(engine.execute(sphereA, sphereB, BooleanOp::Intersection, intersectionMesh,
                         intersectionMetrics, &ws) == Status::Ok);
    CHECK(isManifold(intersectionMesh, report));
    double sphereVolume = computeMetrics(sphereA).volume;
    double identityError = std::abs(unionMetrics.volume + intersectionMetrics.volume -
                                     2.0 * sphereVolume) / (2.0 * sphereVolume);
    std::cout << "spheres V/F=" << sphereA.vertices.size() << '/' << sphereA.triangles.size()
              << " union=" << unionMetrics.volume << " intersection=" << intersectionMetrics.volume
              << " identityErr=" << identityError << " components=" << report.components << '\n';
    CHECK(identityError < 1.0e-9);

    Mesh torus = makeTorus(1.2, 0.35, 64, 24);
    ValidationReport torusReport;
    CHECK(validateMesh(torus, torusReport, false) == Status::Ok);
    CHECK(torusReport.components == 1);
    CHECK(torusReport.componentEuler);

    Mesh centralHoleBox = makeBox(0.0, 0.0, 0.0, 0.45, 0.45, 2.0);
    Mesh torusHoleResult;
    Metrics torusHoleMetrics;
    CHECK(engine.execute(torus, centralHoleBox, BooleanOp::Intersection, torusHoleResult,
                         torusHoleMetrics, &ws) == Status::Ok);
    CHECK(torusHoleResult.triangles.empty());

    Mesh distantBox = makeBox(0.0, 0.0, 3.0, 0.5, 0.5, 0.5);
    Mesh torusUnion;
    Metrics torusUnionMetrics;
    CHECK(engine.execute(torus, distantBox, BooleanOp::Union, torusUnion, torusUnionMetrics, &ws) ==
          Status::Ok);
    CHECK(isManifold(torusUnion, report));
    CHECK(report.components == 2);
    double torusVolume = computeMetrics(torus).volume;
    CHECK(relativeVolumeError(torusUnionMetrics.volume, torusVolume + 1.0) < 1.0e-12);
    std::cout << "torus input V/F=" << torus.vertices.size() << '/' << torus.triangles.size()
              << " chi=0 union-with-disjoint-box V/F=" << torusUnion.vertices.size() << '/'
              << torusUnion.triangles.size() << " volume=" << torusUnionMetrics.volume
              << " components=" << report.components << '\n';
}

int main() {
    runBoxIdentities();
    runContactAndInvalidInputs();
    runCurvedAndGenusCases();
    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cerr << g_failures << " CHECK(S) FAILED\n";
    return 1;
}
