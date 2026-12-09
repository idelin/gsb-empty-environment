#include "gsb/gsb_boolean.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numeric>
#include <vector>

using namespace gsb;
using Clock = std::chrono::steady_clock;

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
        auto midpointId = [&](uint32_t a, uint32_t b) -> uint32_t {
            std::pair<uint32_t, uint32_t> key = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
            auto it = midpoint.find(key);
            if (it != midpoint.end()) return it->second;
            const Vec3& p = mesh.vertices[a];
            const Vec3& q = mesh.vertices[b];
            Vec3 r{(p.x + q.x) * 0.5, (p.y + q.y) * 0.5, (p.z + q.z) * 0.5};
            uint32_t id = uint32_t(next.vertices.size());
            next.vertices.push_back(r);
            midpoint.emplace(key, id);
            return id;
        };
        next.triangles.reserve(mesh.triangles.size() * 4);
        for (const auto& t : mesh.triangles) {
            uint32_t a = t[0], b = t[1], c = t[2];
            uint32_t ab = midpointId(a, b);
            uint32_t bc = midpointId(b, c);
            uint32_t ca = midpointId(c, a);
            next.triangles.push_back({a, ab, ca});
            next.triangles.push_back({ab, b, bc});
            next.triangles.push_back({ca, bc, c});
            next.triangles.push_back({ab, bc, ca});
        }
        mesh = std::move(next);
    }
    return mesh;
}

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

struct Timing {
    double min = 0;
    double median = 0;
    double average = 0;
};

Timing timeOperation(BooleanEngine& engine, Workspace& ws, const Mesh& a, const Mesh& b,
                     BooleanOp op, Mesh& out, int warmup, int iterations) {
    Metrics metrics;
    for (int i = 0; i < warmup; ++i) {
        Status status = engine.execute(a, b, op, out, metrics, &ws);
        if (status != Status::Ok) {
            std::fprintf(stderr, "warmup failed: %s\n", statusName(status));
            std::exit(2);
        }
    }
    std::vector<double> samples;
    samples.reserve(iterations);
    for (int i = 0; i < iterations; ++i) {
        auto start = Clock::now();
        Status status = engine.execute(a, b, op, out, metrics, &ws);
        auto finish = Clock::now();
        if (status != Status::Ok) {
            std::fprintf(stderr, "timed run failed: %s\n", statusName(status));
            std::exit(2);
        }
        samples.push_back(milliseconds(finish - start));
    }
    std::sort(samples.begin(), samples.end());
    double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    return {samples.front(), samples[samples.size() / 2], sum / samples.size()};
}

int main(int argc, char** argv) {
    int levels = argc > 1 ? std::atoi(argv[1]) : 6;
    bool merge = argc > 2 ? std::atoi(argv[2]) != 0 : true;
    int iterations = argc > 3 ? std::atoi(argv[3]) : 10;

    Mesh a = subdivide(makeBox(0.0, 0.0, 0.0, 2.0, 1.0, 1.0), levels);
    Mesh b = subdivide(makeBox(1.0, 0.0, 0.0, 2.0, 1.0, 1.0), levels);
    std::printf("benchmark A V/F=%u/%u B V/F=%u/%u merge=%d\n",
                unsigned(a.vertices.size()), unsigned(a.triangles.size()),
                unsigned(b.vertices.size()), unsigned(b.triangles.size()), int(merge));

    EngineConfig config;
    config.mergeCoplanar = merge;
    config.verifyOutput = true;
    BooleanEngine engine(config);
    Workspace ws(config);
    Mesh out;
    Metrics metrics;

    const BooleanOp ops[3] = {BooleanOp::Union, BooleanOp::Intersection, BooleanOp::Difference};
    const char* names[3] = {"union", "intersection", "difference"};
    Timing timings[3];
    for (int i = 0; i < 3; ++i)
        timings[i] = timeOperation(engine, ws, a, b, ops[i], out, 2, iterations);

    Mesh outputs[3];
    Metrics ms[3];
    ValidationReport reports[3];
    for (int i = 0; i < 3; ++i) {
        Status status = engine.execute(a, b, ops[i], outputs[i], ms[i], &ws);
        Status validation = validateMesh(outputs[i], reports[i], false, config);
        std::printf("%-12s status=%s validate=%s V/F=%zu/%zu volume=%.12f area=%.6f "
                    "closed=%d comp=%u boundary=%u nonman=%u euler=%d time min/med/avg=%.3f/%.3f/%.3f ms\n",
                    names[i], statusName(status), statusName(validation),
                    outputs[i].vertices.size(), outputs[i].triangles.size(), ms[i].volume, ms[i].area,
                    int(reports[i].closed && reports[i].manifoldEdges && reports[i].consistentOrientation &&
                        reports[i].manifoldVertices && reports[i].componentEuler),
                    reports[i].components, reports[i].boundaryEdges, reports[i].nonManifoldEdges,
                    int(reports[i].componentEuler), timings[i].min, timings[i].median, timings[i].average);
    }
    double volumeErrorUI = std::abs((ms[0].volume + ms[1].volume) - (16.0 + 16.0)) / 32.0;
    double volumeErrorDI = std::abs((ms[2].volume + ms[1].volume) - 16.0) / 16.0;
    std::printf("volume identity U+I-(A+B)=%.3e rel=%.3e; D+I-A rel=%.3e; workspaceBytes=%zu\n",
                (ms[0].volume + ms[1].volume) - 32.0, volumeErrorUI, volumeErrorDI,
                ws.approximateBytes());
    std::printf("PASS_PERFORMANCE_MEDIAN_MAX=%.3f ms (limit 380)\n",
                std::max({timings[0].median, timings[1].median, timings[2].median}));
    return 0;
}
