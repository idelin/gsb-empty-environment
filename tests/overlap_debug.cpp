#include "gsb/gsb_boolean.hpp"

#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>

using namespace gsb;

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

void dumpObj(const Mesh& m, const char* path) {
    std::ofstream out(path);
    out << std::setprecision(17);
    for (const auto& v : m.vertices) out << "v " << v.x << ' ' << v.y << ' ' << v.z << '\n';
    for (const auto& t : m.triangles)
        out << "f " << t[0] + 1 << ' ' << t[1] + 1 << ' ' << t[2] + 1 << '\n';
}

void dumpCuts(const Workspace& ws) {
    std::cout << "cuts=" << ws.lineSeeds.size() << " contacts=" << ws.contacts.size()
              << " points=" << ws.pointPool.size() << " candidates=" << ws.candidates.size() << '\n';
    for (size_t i = 0; i < ws.lineSeeds.size() && i < 120; ++i) {
        const auto& s = ws.lineSeeds[i];
        const Vec3& p0 = ws.pointPool[s.node0];
        const Vec3& p1 = ws.pointPool[s.node1];
        std::cout << "seed " << i << " gid=" << s.triangleGid << " pair=" << s.pairId
                  << " n0=" << s.node0 << "(" << p0.x << ',' << p0.y << ',' << p0.z << ")"
                  << " n1=" << s.node1 << "(" << p1.x << ',' << p1.y << ',' << p1.z << ")\n";
    }
    for (size_t i = 0; i < ws.contacts.size() && i < 40; ++i) {
        const auto& c = ws.contacts[i];
        std::cout << "contact " << i << " A=" << c.triangleA << " B=" << c.triangleB
                  << " sign=" << int(c.orientationSign) << " n=" << int(c.polygonCount) << '\n';
        for (int k = 0; k < c.polygonCount; ++k) {
            const Vec3& p = ws.pointPool[c.polygonIds[k]];
            std::cout << "  q" << k << " " << p.x << ',' << p.y << ',' << p.z << '\n';
        }
    }
}

int main() {
    Mesh a = makeBox(0, 0, 0, 2, 1, 1);
    Mesh b = makeBox(1, 0, 0, 2, 1, 1);
    EngineConfig config;
    config.mergeCoplanar = true;
    config.verifyOutput = false;
    config.splitSharedVertices = true;
    BooleanEngine engine(config);
    Workspace ws;
    const char* names[3] = {"union", "intersection", "difference"};
    for (int op = 0; op < 3; ++op) {
        Mesh out;
        Metrics metrics;
        Status st = engine.execute(a, b, static_cast<BooleanOp>(op), out, metrics, &ws);
        for (uint32_t ti = 0; ti < out.triangles.size(); ++ti) {
            const auto& t = out.triangles[ti];
            const Vec3& A = out.vertices[t[0]];
            const Vec3& B = out.vertices[t[1]];
            const Vec3& C = out.vertices[t[2]];
            double ux=B.x-A.x, uy=B.y-A.y, uz=B.z-A.z;
            double vx=C.x-A.x, vy=C.y-A.y, vz=C.z-A.z;
            double cx=uy*vz-uz*vy, cy=uz*vx-ux*vz, cz=ux*vy-uy*vx;
            if (cx==0 && cy==0 && cz==0)
                std::cout << "zero-face op=" << op << " ti=" << ti << " ids=" << t[0] << ',' << t[1] << ',' << t[2]
                          << " A=" << std::setprecision(17) << A.x << ',' << A.y << ',' << A.z
                          << " B=" << B.x << ',' << B.y << ',' << B.z << " C=" << C.x << ',' << C.y << ',' << C.z
                          << std::setprecision(6) << '\n';
        }
        ValidationReport report;
        Status vst = validateMesh(out, report, false, config);
        std::cout << names[op] << " engine=" << statusName(st) << " validate=" << statusName(vst)
                  << " V/F=" << out.vertices.size() << '/' << out.triangles.size()
                  << " vol=" << metrics.volume << " area=" << metrics.area
                  << " boundary=" << report.boundaryEdges << " nonman=" << report.nonManifoldEdges
                  << " orientBad=" << report.consistentOrientation << " comp=" << report.components
                  << " msg=" << report.message << " ws=" << ws.approximateBytes() << '\n';
        char path[256];
        std::snprintf(path, sizeof(path), "build/overlap_%s.obj", names[op]);
        dumpObj(out, path);
        if (op == 0) dumpCuts(ws);
    }
    return 0;
}
