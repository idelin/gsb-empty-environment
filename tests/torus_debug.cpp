#include "gsb/gsb_boolean.hpp"

#include <cmath>
#include <fstream>
#include <iostream>

using namespace gsb;

Mesh makeBox(double cx, double cy, double cz, double hx, double hy, double hz) {
    Mesh m;
    m.vertices = {{cx - hx, cy - hy, cz - hz}, {cx + hx, cy - hy, cz - hz},
                  {cx + hx, cy + hy, cz - hz}, {cx - hx, cy + hy, cz - hz},
                  {cx - hx, cy - hy, cz + hz}, {cx + hx, cy - hy, cz + hz},
                  {cx + hx, cy + hy, cz + hz}, {cx - hx, cy + hy, cz + hz}};
    m.triangles = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 5, 4}, {0, 1, 5},
                   {3, 6, 2}, {3, 7, 6}, {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5}};
    return m;
}

Mesh makeTorus(double R, double r, int U, int V) {
    Mesh m;
    const double pi = std::acos(-1.0);
    for (int i = 0; i < U; ++i) {
        double u = 2 * pi * i / U;
        for (int j = 0; j < V; ++j) {
            double v = 2 * pi * j / V;
            double rad = R + r * std::cos(v);
            m.vertices.push_back({rad * std::cos(u), rad * std::sin(u), r * std::sin(v)});
        }
    }
    auto id = [&](int i, int j) { return uint32_t((i % U) * V + (j % V)); };
    for (int i = 0; i < U; ++i)
        for (int j = 0; j < V; ++j) {
            m.triangles.push_back({id(i, j), id(i + 1, j), id(i + 1, j + 1)});
            m.triangles.push_back({id(i, j), id(i + 1, j + 1), id(i, j + 1)});
        }
    Metrics met = computeMetrics(m);
    if (met.volume < 0)
        for (auto& t : m.triangles) std::swap(t[1], t[2]);
    return m;
}

void dump(const Mesh& m, const char* path) {
    std::ofstream f(path);
    for (auto& v : m.vertices) f << "v " << v.x << ' ' << v.y << ' ' << v.z << '\n';
    for (auto& t : m.triangles) f << "f " << t[0] + 1 << ' ' << t[1] + 1 << ' ' << t[2] + 1 << '\n';
}

int main() {
    Mesh torus = makeTorus(1.2, 0.35, 64, 24);
    Mesh box = makeBox(1.2, 0, 0, 0.55, 0.28, 0.9);
    std::cout << "torus V/F=" << torus.vertices.size() << '/' << torus.triangles.size()
              << " box V/F=" << box.vertices.size() << '/' << box.triangles.size() << '\n';
    for (int merge = 0; merge <= 1; ++merge) {
        for (int split = 0; split <= 1; ++split) {
            EngineConfig cfg;
            cfg.mergeCoplanar = merge != 0;
            cfg.splitSharedVertices = split != 0;
            cfg.verifyOutput = false;
            BooleanEngine engine(cfg);
            Workspace ws(cfg);
            Mesh out;
            Metrics met;
            Status st = engine.execute(torus, box, BooleanOp::Intersection, out, met, &ws);
            ValidationReport rep;
            Status vst = validateMesh(out, rep, false, cfg);
            std::cout << "merge=" << merge << " split=" << split << " engine=" << statusName(st)
                      << " validate=" << statusName(vst) << " V/F=" << out.vertices.size() << '/'
                      << out.triangles.size() << " vol=" << met.volume << " area=" << met.area
                      << " boundary=" << rep.boundaryEdges << " nonman=" << rep.nonManifoldEdges
                      << " orientBad=" << !rep.consistentOrientation << " vertexMan=" << rep.manifoldVertices
                      << " euler=" << rep.componentEuler << " comp=" << rep.components
                      << " msg=" << rep.message << '\n';
            if (merge == 0 && split == 0) dump(out, "build/torus_intersection.obj");
        }
    }
    {
        EngineConfig cfg;
        cfg.mergeCoplanar = false;
        cfg.splitSharedVertices = false;
        cfg.refineTJunction = false;
        cfg.verifyOutput = false;
        BooleanEngine engine(cfg);
        Workspace ws(cfg);
        Mesh out;
        Metrics met;
        Status st = engine.execute(torus, box, BooleanOp::Intersection, out, met, &ws);
        ValidationReport rep;
        Status vst = validateMesh(out, rep, false, cfg);
        std::cout << "norefine engine=" << statusName(st) << " validate=" << statusName(vst)
                  << " V/F=" << out.vertices.size() << '/' << out.triangles.size()
                  << " boundary=" << rep.boundaryEdges << " nonman=" << rep.nonManifoldEdges
                  << " orientBad=" << !rep.consistentOrientation << " msg=" << rep.message << '\n';
        dump(out, "build/torus_norefine.obj");
    }
    return 0;
}
