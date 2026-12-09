#include "gsb/gsb_boolean.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <utility>
#include <vector>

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

Mesh subdivide(const Mesh& source, int levels) {
    Mesh mesh = source;
    for (int level = 0; level < levels; ++level) {
        Mesh next;
        next.vertices = mesh.vertices;
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> midpoint;
        auto midpointId = [&](uint32_t a, uint32_t b) {
            auto key = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
            auto it = midpoint.find(key);
            if (it != midpoint.end()) return it->second;
            const Vec3& p = mesh.vertices[a];
            const Vec3& q = mesh.vertices[b];
            uint32_t id = uint32_t(next.vertices.size());
            next.vertices.push_back({(p.x + q.x) * 0.5, (p.y + q.y) * 0.5, (p.z + q.z) * 0.5});
            midpoint.emplace(key, id);
            return id;
        };
        for (const auto& t : mesh.triangles) {
            uint32_t ab = midpointId(t[0], t[1]);
            uint32_t bc = midpointId(t[1], t[2]);
            uint32_t ca = midpointId(t[2], t[0]);
            next.triangles.push_back({t[0], ab, ca});
            next.triangles.push_back({ab, t[1], bc});
            next.triangles.push_back({ca, bc, t[2]});
            next.triangles.push_back({ab, bc, ca});
        }
        mesh = std::move(next);
    }
    return mesh;
}

int main(int argc, char** argv) {
    int levels = argc > 1 ? std::atoi(argv[1]) : 3;
    bool merge = argc > 2 ? std::atoi(argv[2]) != 0 : false;
    bool splitContacts = argc > 3 ? std::atoi(argv[3]) != 0 : false;
    Mesh a = subdivide(makeBox(0, 0, 0, 2, 1, 1), levels);
    Mesh b = subdivide(makeBox(1, 0, 0, 2, 1, 1), levels);
    std::printf("A/F=%zu B/F=%zu merge=%d\n", a.triangles.size(), b.triangles.size(), int(merge));
    EngineConfig config;
    config.mergeCoplanar = merge;
    config.splitSharedVertices = splitContacts;
    BooleanEngine engine(config);
    Workspace ws(config);
    Mesh out;
    Metrics metrics;
    const BooleanOp ops[] = {BooleanOp::Union, BooleanOp::Union, BooleanOp::Intersection,
                             BooleanOp::Difference, BooleanOp::Union};
    const char* names[] = {"union1", "union2", "intersection", "difference", "union3"};
    for (int i = 0; i < 5; ++i) {
        std::printf("call %s...\n", names[i]);
        std::fflush(stdout);
        Status st = engine.execute(a, b, ops[i], out, metrics, &ws);
        std::printf("call %s -> %s V/F=%zu/%zu vol=%.6f ws=%zu\n", names[i], statusName(st),
                    out.vertices.size(), out.triangles.size(), metrics.volume, ws.approximateBytes());
        std::fflush(stdout);
        ValidationReport report;
        Status vst = validateMesh(out, report, false, config);
        std::printf("  validate=%s boundary=%u nonman=%u deg? msg=%s\n", statusName(vst),
                    report.boundaryEdges, report.nonManifoldEdges, report.message.c_str());
        std::fflush(stdout);
        if (i == 0) {
            std::ofstream f("build/reuse6_merge_union.obj");
            for (const auto& v : out.vertices) f << "v " << v.x << ' ' << v.y << ' ' << v.z << '\n';
            for (const auto& t : out.triangles)
                f << "f " << t[0] + 1 << ' ' << t[1] + 1 << ' ' << t[2] + 1 << '\n';
        }
    }
    return 0;
}
