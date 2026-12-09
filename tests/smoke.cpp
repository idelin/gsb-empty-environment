#include "gsb/gsb_boolean.hpp"

#include <cmath>
#include <iostream>

using namespace gsb;

Mesh makeBox(double cx, double cy, double cz, double hx, double hy, double hz) {
    Mesh m;
    m.vertices = {
        {cx - hx, cy - hy, cz - hz}, // 0
        {cx + hx, cy - hy, cz - hz}, // 1
        {cx + hx, cy + hy, cz - hz}, // 2
        {cx - hx, cy + hy, cz - hz}, // 3
        {cx - hx, cy - hy, cz + hz}, // 4
        {cx + hx, cy - hy, cz + hz}, // 5
        {cx + hx, cy + hy, cz + hz}, // 6
        {cx - hx, cy + hy, cz + hz}, // 7
    };
    m.triangles = {
        {0, 2, 1}, {0, 3, 2},
        {4, 5, 6}, {4, 6, 7},
        {0, 5, 4}, {0, 1, 5},
        {3, 6, 2}, {3, 7, 6},
        {0, 4, 7}, {0, 7, 3},
        {1, 2, 6}, {1, 6, 5},
    };
    return m;
}

void runCase(const char* name, const Mesh& a, const Mesh& b, BooleanOp op) {
    BooleanEngine engine;
    Workspace ws;
    Mesh out;
    Metrics metrics;
    Status st = engine.execute(a, b, op, out, metrics, &ws);
    ValidationReport report;
    Status vst = validateMesh(out, report, false);
    std::cout << name << " st=" << statusName(st) << " v=" << metrics.volume
              << " area=" << metrics.area << " V/F=" << out.vertices.size() << "/" << out.triangles.size()
              << " validate=" << statusName(vst) << " closed=" << report.closed
              << " edges=" << report.manifoldEdges << " orient=" << report.consistentOrientation
              << " euler=" << report.componentEuler << " comp=" << report.components
              << " msg=" << report.message << " wsBytes=" << ws.approximateBytes() << "\n";
}

int main() {
    Mesh disjointA = makeBox(-2, 0, 0, 1, 1, 1);
    Mesh disjointB = makeBox(2, 0, 0, 1, 1, 1);
    Mesh big = makeBox(0, 0, 0, 3, 3, 3);
    Mesh small = makeBox(0, 0, 0, 1, 1, 1);
    Mesh equal = makeBox(0, 0, 0, 1, 1, 1);
    runCase("disjoint union", disjointA, disjointB, BooleanOp::Union);
    runCase("disjoint intersection", disjointA, disjointB, BooleanOp::Intersection);
    runCase("disjoint difference", disjointA, disjointB, BooleanOp::Difference);
    runCase("nested union", big, small, BooleanOp::Union);
    runCase("nested intersection", big, small, BooleanOp::Intersection);
    runCase("nested difference", big, small, BooleanOp::Difference);
    runCase("equal union", equal, equal, BooleanOp::Union);
    runCase("equal intersection", equal, equal, BooleanOp::Intersection);
    runCase("equal difference", equal, equal, BooleanOp::Difference);
    Mesh overlapA = makeBox(0, 0, 0, 2, 1, 1);
    Mesh overlapB = makeBox(1, 0, 0, 2, 1, 1);
    runCase("overlap union", overlapA, overlapB, BooleanOp::Union);
    runCase("overlap intersection", overlapA, overlapB, BooleanOp::Intersection);
    runCase("overlap difference", overlapA, overlapB, BooleanOp::Difference);
    return 0;
}
