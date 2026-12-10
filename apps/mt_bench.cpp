// SPDX-License-Identifier: MIT
//
// Stress / differential benchmark driver.
//
//   mt-bench gen    --faces N --out FILE [--seed S]
//   mt-bench fast   MESH [--dump D] [--json J]
//   mt-bench base   MESH [--dump D] [--json J]
//   mt-bench compare A.dump B.dump
//
// `fast` runs the radix/CSR engine from libmesh_topology.  `base` runs the
// classic standard-associative-container scheme
// (std::unordered_map<uint64_t, std::vector<uint32_t>>) with an independent
// downstream analysis.  `compare` checks canonical dumps semantically.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "mesh_topology/mesh_mesh_io.hpp"
#include "mesh_topology/mesh_topology.hpp"
#include "mesh_topology/mesh_topology_report.hpp"

#if defined(__APPLE__)
#include <sys/resource.h>
#else
#include <sys/resource.h>
#endif

namespace {

using mt::Index;
using mt::FaceId;
using mt::CanonicalReport;
using mt::CanonicalLoop;

double secondsNow() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

size_t peakRssBytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    return static_cast<size_t>(usage.ru_maxrss);
#else
    return static_cast<size_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

uint64_t edgeKey(Index a, Index b) {
    if (a > b) std::swap(a, b);
    return (uint64_t(a) << 32) | uint64_t(b);
}

// ---------------------------------------------------------------------------
// Deterministic stress mesh generator: thousands of closed subdivided tetra
// shells + open triangulated grids + non-manifold edge fans + duplicated
// faces + unused dangling vertices.  Exactly `targetFaces` triangles.
// ---------------------------------------------------------------------------
struct Generator {
    std::mt19937_64 rng;
    mt::MeshData mesh;
    uint32_t nextVertex = 0;

    explicit Generator(uint64_t seed) : rng(seed) { mesh.hasPositions = false; }

    uint32_t allocVertices(uint32_t count) {
        const uint32_t base = nextVertex;
        nextVertex += count;
        return base;
    }

    void addTriangle(Index a, Index b, Index c) {
        mesh.triangles.push_back(a);
        mesh.triangles.push_back(b);
        mesh.triangles.push_back(c);
    }

    /// Closed tetrahedron refined `levels` times (faces = 4 * 4^levels).
    void addTetraShell(int levels) {
        const uint32_t offset = allocVertices(4);
        std::vector<Index> localTriangles = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
        std::unordered_map<uint64_t, uint32_t> midpoint;
        midpoint.reserve(4096);
        uint32_t localNext = 4;
        auto mid = [&](Index a, Index b) -> uint32_t {
            const uint64_t key = edgeKey(a, b);
            auto it = midpoint.find(key);
            if (it != midpoint.end()) return it->second;
            const uint32_t id = localNext++;
            midpoint.emplace(key, id);
            return id;
        };
        for (int level = 0; level < levels; ++level) {
            std::vector<Index> refined;
            refined.reserve(localTriangles.size() * 4);
            for (size_t f = 0; f < localTriangles.size(); f += 3) {
                const Index a = localTriangles[f];
                const Index b = localTriangles[f + 1];
                const Index c = localTriangles[f + 2];
                const Index ab = mid(a, b);
                const Index bc = mid(b, c);
                const Index ca = mid(c, a);
                refined.push_back(a);  refined.push_back(ab); refined.push_back(ca);
                refined.push_back(ab); refined.push_back(b);  refined.push_back(bc);
                refined.push_back(ca); refined.push_back(bc); refined.push_back(c);
                refined.push_back(ab); refined.push_back(bc); refined.push_back(ca);
            }
            localTriangles.swap(refined);
        }
        // The midpoint map only knows ids allocated through `mid`; account for
        // every local id up to localNext.
        allocVertices(localNext - 4);
        for (size_t i = 0; i < localTriangles.size(); i += 3) {
            addTriangle(offset + localTriangles[i],
                        offset + localTriangles[i + 1],
                        offset + localTriangles[i + 2]);
        }
    }

    /// Open triangulated gx*gy quad grid with one boundary loop.
    void addGridPatch(uint32_t gx, uint32_t gy) {
        const uint32_t width = gx + 1;
        const uint32_t base = allocVertices(width * (gy + 1));
        for (uint32_t j = 0; j < gy; ++j) {
            for (uint32_t i = 0; i < gx; ++i) {
                const Index a = base + j * width + i;
                const Index b = a + 1;
                const Index c = a + width + 1;
                const Index d = a + width;
                addTriangle(a, b, c);
                addTriangle(a, c, d);
            }
        }
    }

    /// Fan `fanFaces` extra triangles all sharing one existing shell edge.
    void addNonManifoldFan(uint32_t shellFaceCount, uint32_t fanFaces) {
        std::uniform_int_distribution<uint32_t> faceDist(0, shellFaceCount - 1);
        const uint32_t f = faceDist(rng);
        const uint8_t slot = static_cast<uint8_t>(rng() % 3);
        const Index a = mesh.triangles[size_t(3) * f + slot];
        const Index b = mesh.triangles[size_t(3) * f + (slot + 1) % 3];
        for (uint32_t i = 0; i < fanFaces; ++i) {
            const Index apex = allocVertices(1);
            addTriangle(a, b, apex);
        }
    }

    void addDuplicateFace(uint32_t shellFaceCount) {
        std::uniform_int_distribution<uint32_t> faceDist(0, shellFaceCount - 1);
        const uint32_t f = faceDist(rng);
        addTriangle(mesh.triangles[size_t(3) * f],
                    mesh.triangles[size_t(3) * f + 1],
                    mesh.triangles[size_t(3) * f + 2]);
    }

    mt::MeshData build(uint64_t targetFaces) {
        constexpr uint32_t kShellFaces = 4096;   // tetra level 5
        constexpr uint32_t kGridFaces = 2 * 26 * 26; // 1352
        constexpr uint32_t kFanFaces = 100;

        if (targetFaces == 10000000) {
            // Tuned headline workload: 2400 closed refined tetra shells
            // (9,830,400 faces), 100 open grid patches (135,200), 2000
            // duplicated shell faces, 324 non-manifold edge fans (32,400).
            constexpr uint32_t kShellCount = 2400;
            constexpr uint32_t kGridCount = 100;
            constexpr uint32_t kDuplicateCount = 2000;
            constexpr uint32_t kFanClusterCount = 324;
            for (uint32_t s = 0; s < kShellCount; ++s) addTetraShell(5);
            const uint32_t shellFaceCount = kShellCount * kShellFaces;
            for (uint32_t g = 0; g < kGridCount; ++g) addGridPatch(26, 26);
            for (uint32_t d = 0; d < kDuplicateCount; ++d)
                addDuplicateFace(shellFaceCount);
            for (uint32_t f = 0; f < kFanClusterCount; ++f)
                addNonManifoldFan(shellFaceCount, kFanFaces);
            mesh.vertexCount = nextVertex + 5000; // 5000 isolated dangling vertices
            return std::move(mesh);
        }

        uint64_t added = 0;
        if (targetFaces >= kShellFaces) {
            // ~98.304% closed shells, matching the 10M tuned composition.
            const uint64_t shellBudget = targetFaces * 98304ULL / 100000ULL;
            uint64_t shellCount = shellBudget / kShellFaces;
            if (shellCount == 0) shellCount = 1;
            for (uint64_t s = 0; s < shellCount; ++s) addTetraShell(5);
            added = shellCount * kShellFaces;
        } else {
            int level = 0;
            while (uint64_t(4) * (1u << (2 * (level + 1))) <= targetFaces) ++level;
            addTetraShell(level);
            added = uint64_t(4) * (1u << (2 * level));
        }
        const uint32_t shellFaceCount = static_cast<uint32_t>(added);

        while (added + kGridFaces <= targetFaces - 100) {
            addGridPatch(26, 26);
            added += kGridFaces;
        }
        while (added + kFanFaces <= targetFaces) {
            addNonManifoldFan(shellFaceCount, kFanFaces);
            added += kFanFaces;
        }
        while (added < targetFaces) {
            addDuplicateFace(shellFaceCount);
            ++added;
        }

        const uint32_t dangling = targetFaces >= 1000000 ? 5000u
                                                         : static_cast<uint32_t>(targetFaces / 1000);
        mesh.vertexCount = nextVertex + dangling;
        return std::move(mesh);
    }
};

// ---------------------------------------------------------------------------
// Classic baseline: unordered_map<edgeKey, vector<packed ref>> + independent
// downstream canonicalization.
// ---------------------------------------------------------------------------
struct BaselineRow {
    uint64_t key;
    std::vector<uint32_t> refs; // packed (face<<2)|localEdge
};

CanonicalReport runBaseline(const mt::MeshData& mesh, double& buildSeconds) {
    const double t0 = secondsNow();
    const uint32_t faceCount = static_cast<uint32_t>(mesh.triangles.size() / 3);
    const uint32_t vertexCount = mesh.vertexCount;

    std::unordered_map<uint64_t, std::vector<uint32_t>> edgeMap;
    for (uint32_t f = 0; f < faceCount; ++f) {
        const Index v0 = mesh.triangles[3 * f];
        const Index v1 = mesh.triangles[3 * f + 1];
        const Index v2 = mesh.triangles[3 * f + 2];
        const Index vs[3] = {v0, v1, v2};
        const Index ve[3] = {v1, v2, v0};
        for (uint8_t s = 0; s < 3; ++s) {
            const uint64_t key = edgeKey(vs[s], ve[s]);
            edgeMap[key].push_back((f << 2) | uint32_t(s));
        }
    }

    std::vector<BaselineRow> rows;
    rows.reserve(edgeMap.size());
    for (auto& entry : edgeMap) {
        rows.push_back(BaselineRow{entry.first, std::move(entry.second)});
    }
    std::unordered_map<uint64_t, std::vector<uint32_t>>().swap(edgeMap);
    std::sort(rows.begin(), rows.end(),
              [](const BaselineRow& a, const BaselineRow& b) {
                  return a.key < b.key;
              });

    CanonicalReport report;
    report.faceCount = faceCount;
    report.vertexCount = vertexCount;
    report.acceptedFaceCount = faceCount;
    report.edgeCount = rows.size();

    const uint32_t edgeCount = static_cast<uint32_t>(rows.size());
    std::vector<uint8_t> kind(edgeCount);
    std::vector<uint32_t> boundaryEdges;
    std::vector<uint32_t> nonManifoldEdges;
    uint64_t boundaryCount = 0, manifoldCount = 0, nonManifoldCount = 0;
    for (uint32_t e = 0; e < edgeCount; ++e) {
        const uint32_t c = static_cast<uint32_t>(rows[e].refs.size());
        if (c == 1) {
            kind[e] = 1;
            boundaryEdges.push_back(e);
            report.boundaryKeys.push_back(rows[e].key);
            ++boundaryCount;
        } else if (c == 2) {
            kind[e] = 2;
            ++manifoldCount;
        } else {
            kind[e] = 3;
            nonManifoldEdges.push_back(e);
            report.nonManifoldKeys.push_back(rows[e].key);
            ++nonManifoldCount;
        }
    }
    report.boundaryEdgeCount = boundaryCount;
    report.manifoldEdgeCount = manifoldCount;
    report.nonManifoldEdgeCount = nonManifoldCount;

    // Dangling vertices.
    std::vector<uint8_t> used(vertexCount, 0);
    for (const BaselineRow& row : rows) {
        used[uint32_t(row.key >> 32)] = 1;
        used[uint32_t(row.key & 0xFFFFFFFFu)] = 1;
    }
    for (uint32_t v = 0; v < vertexCount; ++v) {
        if (!used[v]) report.danglingVertices.push_back(v);
    }

    // Boundary loop tracing (same canonical rule as the fast engine).
    if (!boundaryEdges.empty()) {
        const uint32_t bCount = static_cast<uint32_t>(boundaryEdges.size());
        std::vector<uint32_t> degree(vertexCount, 0);
        auto lowOf = [&](uint32_t e) -> Index { return Index(rows[e].key >> 32); };
        auto highOf = [&](uint32_t e) -> Index {
            return Index(rows[e].key & 0xFFFFFFFFu);
        };
        for (uint32_t e : boundaryEdges) {
            ++degree[lowOf(e)];
            ++degree[highOf(e)];
        }
        std::vector<uint32_t> offset(vertexCount + 1, 0);
        for (uint32_t v = 0; v < vertexCount; ++v)
            offset[v + 1] = offset[v] + degree[v];
        for (uint32_t v = 0; v < vertexCount; ++v) degree[v] = offset[v];
        std::vector<uint32_t> incidences(2 * bCount);
        for (uint32_t e : boundaryEdges) {
            incidences[degree[lowOf(e)]++] = e;
            incidences[degree[highOf(e)]++] = e;
        }
        std::vector<uint8_t> visited(edgeCount, 0);

        struct Trail {
            std::vector<Index> vertices;
            std::vector<uint32_t> edges;
            bool closed;
        };
        std::vector<Trail> trails;
        trails.reserve(bCount);
        auto other = [&](uint32_t e, Index at) -> Index {
            return lowOf(e) == at ? highOf(e) : lowOf(e);
        };
        for (uint32_t start : boundaryEdges) {
            if (visited[start]) continue;
            visited[start] = 1;
            Trail trail;
            const Index startVertex = lowOf(start);
            Index current = highOf(start);
            uint32_t incoming = start;
            trail.vertices.push_back(startVertex);
            trail.vertices.push_back(current);
            trail.edges.push_back(start);
            bool closed = false;
            for (uint64_t step = 0; step < 2ULL * bCount + 16; ++step) {
                uint32_t best = std::numeric_limits<uint32_t>::max();
                Index bestOther = std::numeric_limits<Index>::max();
                for (uint32_t p = offset[current]; p < offset[current + 1]; ++p) {
                    const uint32_t candidate = incidences[p];
                    if (candidate == incoming || visited[candidate]) continue;
                    const Index o = other(candidate, current);
                    if (o < bestOther) {
                        bestOther = o;
                        best = candidate;
                    }
                }
                if (best == std::numeric_limits<uint32_t>::max()) break;
                visited[best] = 1;
                trail.edges.push_back(best);
                if (bestOther == startVertex) {
                    closed = true;
                    break;
                }
                trail.vertices.push_back(bestOther);
                incoming = best;
                current = bestOther;
            }
            trail.closed = closed;

            // Canonicalize.
            if (closed && trail.vertices.size() >= 3) {
                size_t pivot = 0;
                for (size_t i = 1; i < trail.vertices.size(); ++i)
                    if (trail.vertices[i] < trail.vertices[pivot]) pivot = i;
                const size_t k = trail.vertices.size();
                std::vector<Index> fv(k), rv(k);
                std::vector<uint32_t> fe(k), re(k);
                for (size_t i = 0; i < k; ++i) {
                    fv[i] = trail.vertices[(pivot + i) % k];
                    fe[i] = trail.edges[(pivot + i) % k];
                    rv[i] = trail.vertices[(pivot + k - i) % k];
                    re[i] = trail.edges[(pivot + k - 1 - i) % k];
                }
                if (rv < fv) {
                    trail.vertices = std::move(rv);
                    trail.edges = std::move(re);
                } else {
                    trail.vertices = std::move(fv);
                    trail.edges = std::move(fe);
                }
            } else if (trail.vertices.size() >= 2 &&
                       trail.vertices.front() > trail.vertices.back()) {
                std::reverse(trail.vertices.begin(), trail.vertices.end());
                std::reverse(trail.edges.begin(), trail.edges.end());
                trail.closed = false;
            }
            trails.push_back(std::move(trail));
        }
        std::vector<uint32_t> order(trails.size());
        std::iota(order.begin(), order.end(), uint32_t{0});
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (trails[a].vertices != trails[b].vertices)
                return trails[a].vertices < trails[b].vertices;
            return trails[a].closed > trails[b].closed;
        });
        for (uint32_t id : order) {
            CanonicalLoop loop;
            loop.closed = trails[id].closed;
            loop.vertices = trails[id].vertices;
            for (uint32_t e : trails[id].edges) loop.edgeKeys.push_back(rows[e].key);
            std::sort(loop.edgeKeys.begin(), loop.edgeKeys.end());
            report.loops.push_back(std::move(loop));
        }
    }

    // DSU shells.
    std::vector<int32_t> dsu(faceCount, -1);
    auto findRoot = [&](int32_t x) {
        int32_t root = x;
        while (dsu[root] >= 0) root = dsu[root];
        while (dsu[x] >= 0) {
            const int32_t parent = dsu[x];
            dsu[x] = root;
            x = parent;
        }
        return root;
    };
    for (const BaselineRow& row : rows) {
        const FaceId first = FaceId(row.refs.front() >> 2);
        for (size_t j = 1; j < row.refs.size(); ++j) {
            const FaceId other = FaceId(row.refs[j] >> 2);
            int32_t ra = findRoot(first), rb = findRoot(other);
            if (ra == rb) continue;
            if (dsu[ra] > dsu[rb]) std::swap(ra, rb);
            dsu[ra] += dsu[rb];
            dsu[rb] = ra;
        }
    }
    report.componentOfFace.assign(faceCount, mt::kInvalidFace);
    std::vector<uint32_t> rootComponent(faceCount, mt::kInvalidFace);
    uint32_t shellCount = 0;
    for (uint32_t f = 0; f < faceCount; ++f) {
        const int32_t root = findRoot(int32_t(f));
        if (rootComponent[uint32_t(root)] == mt::kInvalidFace)
            rootComponent[uint32_t(root)] = shellCount++;
        report.componentOfFace[f] = rootComponent[uint32_t(root)];
    }
    std::vector<uint32_t> counts(shellCount, 0);
    for (uint32_t c : report.componentOfFace) ++counts[c];
    report.shellOffset.assign(shellCount + 1, 0);
    for (uint32_t c = 0; c < shellCount; ++c)
        report.shellOffset[c + 1] = report.shellOffset[c] + counts[c];
    report.shellFaces.resize(faceCount);
    std::vector<uint32_t> cursor = report.shellOffset;
    for (uint32_t f = 0; f < faceCount; ++f) {
        const uint32_t c = report.componentOfFace[f];
        report.shellFaces[cursor[c]++] = f;
    }
    report.shellCount = shellCount;
    report.shellClosed.assign(shellCount, 1);
    report.shellHasNonManifold.assign(shellCount, 0);
    std::vector<uint32_t> shellBoundary(shellCount, 0);
    for (uint32_t e = 0; e < edgeCount; ++e) {
        const FaceId f = FaceId(rows[e].refs.front() >> 2);
        const uint32_t c = report.componentOfFace[f];
        if (kind[e] == 1) ++shellBoundary[c];
        if (kind[e] == 3) report.shellHasNonManifold[c] = 1;
    }
    for (uint32_t c = 0; c < shellCount; ++c) {
        report.shellClosed[c] = shellBoundary[c] == 0 ? 1u : 0u;
        if (report.shellClosed[c]) report.closedShellIds.push_back(c);
    }

    buildSeconds = secondsNow() - t0;
    return report;
}

int writeReportOutputs(const CanonicalReport& report, const std::string& dumpPath,
                       const std::string& jsonPath) {
    if (!dumpPath.empty()) {
        std::ofstream out(dumpPath, std::ios::binary | std::ios::trunc);
        if (!out || !mt::writeCanonicalDump(report, out)) {
            std::cerr << "error: cannot write dump " << dumpPath << '\n';
            return 2;
        }
    }
    const std::string json = mt::toJson(report, false);
    if (!jsonPath.empty()) {
        std::ofstream out(jsonPath, std::ios::trunc);
        if (!out) {
            std::cerr << "error: cannot write json " << jsonPath << '\n';
            return 2;
        }
        out << json;
    } else {
        std::cout << json;
    }
    return 0;
}

int cmdGen(const std::vector<std::string>& args) {
    uint64_t faces = 10000000;
    uint64_t seed = 20261211;
    std::string outPath;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--faces" && i + 1 < args.size()) faces = std::stoull(args[++i]);
        else if (args[i] == "--seed" && i + 1 < args.size()) seed = std::stoull(args[++i]);
        else if (args[i] == "--out" && i + 1 < args.size()) outPath = args[++i];
        else {
            std::cerr << "gen: unknown/missing argument at '" << args[i] << "'\n";
            return 2;
        }
    }
    if (outPath.empty()) {
        const char* tmp = std::getenv("TMPDIR");
        outPath = std::string(tmp ? tmp : "/tmp") + "/mt_mesh_" +
                  std::to_string(faces) + ".mtm";
    }
    std::cerr << "generating " << faces << " faces (seed=" << seed
              << ") -> " << outPath << '\n';
    const double t0 = secondsNow();
    Generator generator(seed);
    mt::MeshData mesh = generator.build(faces);
    std::string error;
    if (!mt::writeMtm(outPath, mesh, error)) {
        std::cerr << "gen: " << error << '\n';
        return 2;
    }
    std::cerr << "generated vertices=" << mesh.vertexCount
              << " indices=" << mesh.triangles.size()
              << " write=" << secondsNow() - t0 << "s"
              << " peakRss=" << peakRssBytes() << "B\n";
    return 0;
}

int cmdFast(const std::vector<std::string>& args) {
    if (args.empty()) {
        std::cerr << "fast: missing mesh path\n";
        return 2;
    }
    const std::string meshPath = args[0];
    std::string dumpPath, jsonPath;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dump" && i + 1 < args.size()) dumpPath = args[++i];
        else if (args[i] == "--json" && i + 1 < args.size()) jsonPath = args[++i];
        else {
            std::cerr << "fast: unknown argument '" << args[i] << "'\n";
            return 2;
        }
    }
    mt::MeshData mesh;
    std::string error;
    if (!mt::loadMeshFile(meshPath, mesh, error)) {
        std::cerr << "fast: " << error << '\n';
        return 2;
    }
    mt::Options options;
    options.vertexCount = mesh.vertexCount;
    if (mesh.hasPositions)
        options.positions = std::span<const double>(mesh.positions.data(),
                                                    mesh.positions.size());
    const double t0 = secondsNow();
    mt::Topology topology = mt::buildTopology(
        std::span<const Index>(mesh.triangles.data(), mesh.triangles.size()),
        options);
    const double wall = secondsNow() - t0;
    if (!topology.buildCompleted) {
        std::cerr << "fast: validation rejected " << topology.issues.size()
                  << " issues\n";
        return 3;
    }
    uint64_t boundaryCount = 0, manifoldCount = 0, nonManifoldCount = 0;
    for (uint8_t kind : topology.edgeKind) {
        if (kind == static_cast<uint8_t>(mt::EdgeClass::Boundary)) ++boundaryCount;
        else if (kind == static_cast<uint8_t>(mt::EdgeClass::Manifold)) ++manifoldCount;
        else ++nonManifoldCount;
    }
    if (!dumpPath.empty()) {
        std::ofstream dump(dumpPath, std::ios::binary | std::ios::trunc);
        if (!dump || !mt::writeTopologyCanonicalDump(topology, dump)) {
            std::cerr << "fast: cannot write dump " << dumpPath << '\n';
            return 2;
        }
    }
    if (!jsonPath.empty()) {
        CanonicalReport report = mt::makeCanonicalReport(topology);
        std::ofstream json(jsonPath, std::ios::trunc);
        if (!json) {
            std::cerr << "fast: cannot write json " << jsonPath << '\n';
            return 2;
        }
        json << mt::toJson(report, false);
    }
    std::cerr << "MTBENCH engine=fast faces=" << topology.faceCount
              << " vertices=" << topology.vertexCount
              << " edges=" << topology.edgeCount()
              << " boundary=" << boundaryCount
              << " manifold=" << manifoldCount
              << " nonManifold=" << nonManifoldCount
              << " loops=" << topology.loopCount()
              << " dangling=" << topology.danglingVertices.size()
              << " shells=" << topology.shellCount()
              << " closedShells=" << topology.closedShellIds.size()
              << " build_seconds=" << topology.buildSeconds
              << " wall_seconds=" << wall
              << " engine_peak_rss_bytes=" << topology.peakRssBytes
              << " process_peak_rss_bytes=" << peakRssBytes() << '\n';
    return 0;
}

int cmdBase(const std::vector<std::string>& args) {
    if (args.empty()) {
        std::cerr << "base: missing mesh path\n";
        return 2;
    }
    const std::string meshPath = args[0];
    std::string dumpPath, jsonPath;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dump" && i + 1 < args.size()) dumpPath = args[++i];
        else if (args[i] == "--json" && i + 1 < args.size()) jsonPath = args[++i];
        else {
            std::cerr << "base: unknown argument '" << args[i] << "'\n";
            return 2;
        }
    }
    mt::MeshData mesh;
    std::string error;
    if (!mt::loadMeshFile(meshPath, mesh, error)) {
        std::cerr << "base: " << error << '\n';
        return 2;
    }
    double buildSeconds = 0.0;
    CanonicalReport report = runBaseline(mesh, buildSeconds);
    if (int rc = writeReportOutputs(report, dumpPath, jsonPath); rc != 0)
        return rc;
    std::cerr << "MTBENCH engine=base faces=" << report.faceCount
              << " vertices=" << report.vertexCount
              << " edges=" << report.edgeCount
              << " boundary=" << report.boundaryEdgeCount
              << " manifold=" << report.manifoldEdgeCount
              << " nonManifold=" << report.nonManifoldEdgeCount
              << " loops=" << report.loops.size()
              << " dangling=" << report.danglingVertices.size()
              << " shells=" << report.shellCount
              << " closedShells=" << report.closedShellIds.size()
              << " build_seconds=" << buildSeconds
              << " peak_rss_bytes=" << peakRssBytes() << '\n';
    return 0;
}

int cmdCompare(const std::vector<std::string>& args) {
    if (args.size() < 2) {
        std::cerr << "compare: expected A.dump B.dump\n";
        return 2;
    }
    CanonicalReport a, b;
    {
        std::ifstream inA(args[0], std::ios::binary);
        std::ifstream inB(args[1], std::ios::binary);
        if (!inA || !mt::readCanonicalDump(inA, a)) {
            std::cerr << "compare: cannot read " << args[0] << '\n';
            return 2;
        }
        if (!inB || !mt::readCanonicalDump(inB, b)) {
            std::cerr << "compare: cannot read " << args[1] << '\n';
            return 2;
        }
    }
    std::string difference;
    if (mt::reportsEqual(a, b, &difference)) {
        std::cout << "COMPARE MATCH: faces=" << a.faceCount
                  << " edges=" << a.edgeCount
                  << " nonManifold=" << a.nonManifoldKeys.size()
                  << " boundary=" << a.boundaryKeys.size()
                  << " loops=" << a.loops.size()
                  << " shells=" << a.shellCount
                  << " closedShells=" << a.closedShellIds.size()
                  << " dangling=" << a.danglingVertices.size() << '\n';
        return 0;
    }
    std::cout << "COMPARE DIFF: " << difference << '\n';
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: mt-bench gen|fast|base|compare ...\n";
        return 2;
    }
    const std::string command = argv[1];
    std::vector<std::string> args(argv + 2, argv + argc);
    if (command == "gen") return cmdGen(args);
    if (command == "fast") return cmdFast(args);
    if (command == "base") return cmdBase(args);
    if (command == "compare") return cmdCompare(args);
    std::cerr << "unknown command: " << command << '\n';
    return 2;
}
