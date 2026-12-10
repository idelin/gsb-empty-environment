// SPDX-License-Identifier: MIT
//
// Correctness suite: hand-built topology cases plus randomized differential
// testing against an independent std::map-based reference implementation.
// Also exercises the C ABI and the canonical dump round trip.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <algorithm>
#include <numeric>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "mesh_topology/mesh_topology.hpp"
#include "mesh_topology/mesh_topology_report.hpp"
#include "mesh_topology/mesh_topology_c.h"

namespace {

int g_failures = 0;
int g_checks = 0;

#define MT_CHECK(condition)                                                                   \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(condition)) {                                                                 \
            ++g_failures;                                                                    \
            std::cerr << "CHECK FAILED " << __FILE__ << ':' << __LINE__ << ": " #condition   \
                      << '\n';                                                               \
        }                                                                                    \
    } while (0)

#define MT_CHECK_MSG(condition, message)                                                     \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(condition)) {                                                                 \
            ++g_failures;                                                                    \
            std::cerr << "CHECK FAILED " << __FILE__ << ':' << __LINE__ << ": "              \
                      << (message) << '\n';                                                  \
        }                                                                                    \
    } while (0)

uint64_t keyOf(uint32_t a, uint32_t b) {
    if (a > b) std::swap(a, b);
    return (uint64_t(a) << 32) | uint64_t(b);
}

// ---------------------------------------------------------------------------
// Independent naive reference: std::map<key, vector<occurrence>>.
// ---------------------------------------------------------------------------
struct RefOcc {
    uint32_t face;
    uint8_t slot;
};

mt::CanonicalReport referenceBuild(const std::vector<mt::Index>& triangles,
                                  uint32_t vertexCount) {
    mt::CanonicalReport report;
    const uint32_t faceCount = uint32_t(triangles.size() / 3);
    report.faceCount = faceCount;
    report.vertexCount = vertexCount;

    std::map<uint64_t, std::vector<RefOcc>> edgeMap;
    std::vector<uint8_t> faceValid(faceCount, 0);
    uint32_t acceptedCount = 0;
    for (uint32_t f = 0; f < faceCount; ++f) {
        const uint32_t v[3] = {triangles[3 * f], triangles[3 * f + 1],
                               triangles[3 * f + 2]};
        if (v[0] == v[1] || v[1] == v[2] || v[0] == v[2]) continue;
        ++acceptedCount;
        faceValid[f] = 1;
        const uint32_t e0[3] = {v[0], v[1], v[2]};
        const uint32_t e1[3] = {v[1], v[2], v[0]};
        for (uint8_t s = 0; s < 3; ++s) {
            edgeMap[keyOf(e0[s], e1[s])].push_back(RefOcc{f, s});
        }
    }
    report.acceptedFaceCount = acceptedCount;

    std::vector<uint64_t> keys;
    for (const auto& entry : edgeMap) keys.push_back(entry.first);
    const uint32_t E = uint32_t(keys.size());
    report.edgeCount = E;

    std::vector<uint8_t> kind(E);
    std::vector<uint32_t> boundaryIds;
    for (uint32_t e = 0; e < E; ++e) {
        const auto it = edgeMap.find(keys[e]);
        const uint32_t c = uint32_t(it->second.size());
        if (c == 1) {
            kind[e] = 1;
            boundaryIds.push_back(e);
            report.boundaryKeys.push_back(keys[e]);
            ++report.boundaryEdgeCount;
        } else if (c == 2) {
            kind[e] = 2;
            ++report.manifoldEdgeCount;
        } else {
            kind[e] = 3;
            report.nonManifoldKeys.push_back(keys[e]);
            ++report.nonManifoldEdgeCount;
        }
    }

    std::vector<uint8_t> used(vertexCount, 0);
    for (uint64_t k : keys) {
        used[uint32_t(k >> 32)] = 1;
        used[uint32_t(k & 0xffffffffu)] = 1;
    }
    for (uint32_t v = 0; v < vertexCount; ++v)
        if (!used[v]) report.danglingVertices.push_back(v);

    // Boundary loops with the documented deterministic tie-break.
    if (!boundaryIds.empty()) {
        const uint32_t B = uint32_t(boundaryIds.size());
        auto low = [&](uint32_t e) { return uint32_t(keys[e] >> 32); };
        auto high = [&](uint32_t e) { return uint32_t(keys[e] & 0xffffffffu); };
        std::vector<std::vector<uint32_t>> atVertex(vertexCount);
        for (uint32_t e : boundaryIds) {
            atVertex[low(e)].push_back(e);
            atVertex[high(e)].push_back(e);
        }
        std::vector<uint8_t> visited(E, 0);
        struct Trail {
            std::vector<uint32_t> verts;
            std::vector<uint32_t> edges;
            bool closed;
        };
        std::vector<Trail> trails;
        for (uint32_t start : boundaryIds) {
            if (visited[start]) continue;
            visited[start] = 1;
            Trail tr;
            const uint32_t sv = low(start);
            uint32_t cur = high(start);
            uint32_t incoming = start;
            tr.verts = {sv, cur};
            tr.edges = {start};
            bool closed = false;
            for (uint64_t step = 0; step < 2ULL * B + 16; ++step) {
                uint32_t best = UINT32_MAX;
                uint32_t bestOther = UINT32_MAX;
                for (uint32_t candidate : atVertex[cur]) {
                    if (candidate == incoming || visited[candidate]) continue;
                    const uint32_t other =
                        low(candidate) == cur ? high(candidate) : low(candidate);
                    if (other < bestOther) {
                        bestOther = other;
                        best = candidate;
                    }
                }
                if (best == UINT32_MAX) break;
                visited[best] = 1;
                tr.edges.push_back(best);
                if (bestOther == sv) {
                    closed = true;
                    break;
                }
                tr.verts.push_back(bestOther);
                incoming = best;
                cur = bestOther;
            }
            tr.closed = closed;
            if (closed && tr.verts.size() >= 3) {
                size_t p = 0;
                for (size_t i = 1; i < tr.verts.size(); ++i)
                    if (tr.verts[i] < tr.verts[p]) p = i;
                const size_t k = tr.verts.size();
                std::vector<uint32_t> fv(k), rv(k), fe(k), re(k);
                for (size_t i = 0; i < k; ++i) {
                    fv[i] = tr.verts[(p + i) % k];
                    fe[i] = tr.edges[(p + i) % k];
                    rv[i] = tr.verts[(p + k - i) % k];
                    re[i] = tr.edges[(p + k - 1 - i) % k];
                }
                if (rv < fv) {
                    tr.verts = std::move(rv);
                    tr.edges = std::move(re);
                } else {
                    tr.verts = std::move(fv);
                    tr.edges = std::move(fe);
                }
            } else if (tr.verts.size() >= 2 && tr.verts.front() > tr.verts.back()) {
                std::reverse(tr.verts.begin(), tr.verts.end());
                std::reverse(tr.edges.begin(), tr.edges.end());
                tr.closed = false;
            }
            trails.push_back(std::move(tr));
        }
        std::vector<uint32_t> order(trails.size());
        std::iota(order.begin(), order.end(), uint32_t{0});
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (trails[a].verts != trails[b].verts)
                return trails[a].verts < trails[b].verts;
            return trails[a].closed > trails[b].closed;
        });
        for (uint32_t id : order) {
            mt::CanonicalLoop loop;
            loop.closed = trails[id].closed;
            loop.vertices = trails[id].verts;
            for (uint32_t e : trails[id].edges) loop.edgeKeys.push_back(keys[e]);
            std::sort(loop.edgeKeys.begin(), loop.edgeKeys.end());
            report.loops.push_back(std::move(loop));
        }
    }

    // DSU shells over original face ids.
    std::vector<int32_t> dsu(faceCount, -1);
    auto findRoot = [&](int32_t x) {
        int32_t r = x;
        while (dsu[r] >= 0) r = dsu[r];
        while (dsu[x] >= 0) {
            const int32_t p = dsu[x];
            dsu[x] = r;
            x = p;
        }
        return r;
    };
    for (uint32_t e = 0; e < E; ++e) {
        const auto& refs = edgeMap.find(keys[e])->second;
        const uint32_t first = refs.front().face;
        for (size_t j = 1; j < refs.size(); ++j) {
            const uint32_t other = refs[j].face;
            int32_t ra = findRoot(int32_t(first)), rb = findRoot(int32_t(other));
            if (ra == rb) continue;
            if (dsu[ra] > dsu[rb]) std::swap(ra, rb);
            dsu[ra] += dsu[rb];
            dsu[rb] = ra;
        }
    }
    report.componentOfFace.assign(faceCount, mt::kInvalidFace);
    std::vector<uint32_t> rootCid(faceCount, mt::kInvalidFace);
    uint32_t shells = 0;
    for (uint32_t f = 0; f < faceCount; ++f) {
        if (!faceValid[f]) continue;
        const int32_t r = findRoot(int32_t(f));
        if (rootCid[uint32_t(r)] == mt::kInvalidFace)
            rootCid[uint32_t(r)] = shells++;
        report.componentOfFace[f] = rootCid[uint32_t(r)];
    }
    std::vector<uint32_t> sizes(shells, 0);
    for (uint32_t f = 0; f < faceCount; ++f) {
        if (report.componentOfFace[f] != mt::kInvalidFace)
            ++sizes[report.componentOfFace[f]];
    }
    report.shellOffset.assign(shells + 1, 0);
    for (uint32_t c = 0; c < shells; ++c)
        report.shellOffset[c + 1] = report.shellOffset[c] + sizes[c];
    report.shellFaces.resize(acceptedCount);
    std::vector<uint32_t> cursor = report.shellOffset;
    for (uint32_t f = 0; f < faceCount; ++f) {
        const uint32_t c = report.componentOfFace[f];
        if (c == mt::kInvalidFace) continue;
        report.shellFaces[cursor[c]++] = f;
    }
    report.shellCount = shells;
    report.shellClosed.assign(shells, 1);
    report.shellHasNonManifold.assign(shells, 0);
    std::vector<uint32_t> bnd(shells, 0);
    for (uint32_t e = 0; e < E; ++e) {
        const uint32_t f = edgeMap.find(keys[e])->second.front().face;
        const uint32_t c = report.componentOfFace[f];
        if (kind[e] == 1) ++bnd[c];
        if (kind[e] == 3) report.shellHasNonManifold[c] = 1;
    }
    for (uint32_t c = 0; c < shells; ++c) {
        report.shellClosed[c] = bnd[c] == 0;
        if (report.shellClosed[c]) report.closedShellIds.push_back(c);
    }
    return report;
}

void expectReportsMatch(const std::vector<mt::Index>& triangles,
                        uint32_t vertexCount, const mt::Options& options,
                        const char* context) {
    mt::Topology topo = mt::buildTopology(triangles, options);
    MT_CHECK_MSG(topo.buildCompleted, std::string(context) + ": build completed");
    mt::CanonicalReport fast = mt::makeCanonicalReport(topo);
    // The reference only receives accepted faces in the skip-invalid fuzz
    // paths; callers that pass all-valid meshes use the same array.
    mt::CanonicalReport ref = referenceBuild(triangles, vertexCount);
    std::string diff;
    const bool equal = mt::reportsEqual(ref, fast, &diff);
    MT_CHECK_MSG(equal, std::string(context) + " report mismatch: " + diff);
    if (!equal) {
        std::cerr << "  context: " << context
                  << " faces=" << triangles.size() / 3 << " V=" << vertexCount
                  << '\n';
    }
}

// --- Hand-built cases -------------------------------------------------------

void testTwoTrianglesManifold() {
    // Two triangles sharing edge (0,2): one boundary loop 0-1-2-3.
    std::vector<mt::Index> tri = {0, 1, 2, 0, 2, 3};
    mt::Options opt;
    opt.vertexCount = 4;
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.buildCompleted);
    MT_CHECK(t.edgeCount() == 5);
    MT_CHECK(t.boundaryEdgeIds.size() == 4);
    MT_CHECK(t.nonManifoldEdgeIds.empty());
    MT_CHECK(t.loopCount() == 1);
    MT_CHECK(t.loop(0).closed());
    MT_CHECK(t.loop(0).vertexCount() == 4);
    MT_CHECK(t.loop(0).vertex(0) == 0); // canonical rotation starts at min
    MT_CHECK(t.shellCount() == 1);
    MT_CHECK(!t.shell(0).closed());
    MT_CHECK(t.shell(0).faceCount() == 2);
    MT_CHECK(t.danglingVertices.empty());
    expectReportsMatch(tri, 4, opt, "two-triangles");
}

void testNonManifoldFan() {
    // Three triangles sharing edge (0,1) with distinct apices 2,3,4.
    std::vector<mt::Index> tri = {0, 1, 2, 0, 1, 3, 0, 1, 4};
    mt::Options opt;
    opt.vertexCount = 5;
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.buildCompleted);
    MT_CHECK(t.nonManifoldEdgeIds.size() == 1);
    MT_CHECK(t.edgeKey(t.nonManifoldEdgeIds[0]) == keyOf(0, 1));
    MT_CHECK(t.edgeRefCount(t.nonManifoldEdgeIds[0]) == 3);
    MT_CHECK(t.boundaryEdgeIds.size() == 6);
    MT_CHECK(t.shellCount() == 1);
    MT_CHECK(t.shell(0).hasNonManifoldEdge());
    MT_CHECK(!t.shell(0).closed());
    expectReportsMatch(tri, 5, opt, "nm-fan");
}

void testClosedTetraAndDangling() {
    std::vector<mt::Index> tri = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
    mt::Options opt;
    opt.vertexCount = 6; // vertices 4,5 are dangling
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.buildCompleted);
    MT_CHECK(t.edgeCount() == 6);
    MT_CHECK(t.boundaryEdgeIds.empty());
    MT_CHECK(t.nonManifoldEdgeIds.empty());
    MT_CHECK(t.loopCount() == 0);
    MT_CHECK(t.shellCount() == 1);
    MT_CHECK(t.shell(0).closed());
    MT_CHECK(t.closedShellIds.size() == 1);
    MT_CHECK(t.danglingVertices == std::vector<mt::Index>({4, 5}));
    expectReportsMatch(tri, 6, opt, "tetra-dangling");
}

void testTwoDisjointShells() {
    std::vector<mt::Index> tri = {
        0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2,          // tetra 0: faces 0..3
        4, 5, 6, 4, 7, 5, 4, 6, 7, 5, 7, 6,          // tetra 1: faces 4..7
    };
    mt::Options opt;
    opt.vertexCount = 8;
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.shellCount() == 2);
    const std::vector<uint32_t> expectedClosedTwo = {0, 1};
    MT_CHECK(t.closedShellIds == expectedClosedTwo);
    MT_CHECK(t.shell(0).face(0) == 0);
    MT_CHECK(t.shell(0).face(3) == 3);
    MT_CHECK(t.shell(1).face(0) == 4);
    MT_CHECK(t.componentOfFace[0] == 0);
    MT_CHECK(t.componentOfFace[7] == 1);
    expectReportsMatch(tri, 8, opt, "two-shells");
}

void testGridBoundaryLoop() {
    // 2x2 quad grid -> 8 triangles, outer boundary loop with 8 vertices.
    std::vector<mt::Index> tri;
    const uint32_t W = 3;
    for (uint32_t j = 0; j < 2; ++j) {
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t a = j * W + i;
            const uint32_t b = a + 1;
            const uint32_t c = a + W + 1;
            const uint32_t d = a + W;
            tri.insert(tri.end(), {a, b, c, a, c, d});
        }
    }
    mt::Options opt;
    opt.vertexCount = 9;
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.buildCompleted);
    MT_CHECK(t.boundaryEdgeIds.size() == 8);
    MT_CHECK(t.loopCount() == 1);
    MT_CHECK(t.loop(0).closed());
    MT_CHECK(t.loop(0).vertexCount() == 8);
    std::vector<mt::Index> loopVerts;
    for (uint32_t i = 0; i < t.loop(0).vertexCount(); ++i)
        loopVerts.push_back(t.loop(0).vertex(i));
    MT_CHECK(loopVerts.front() == 0);
    // Every boundary vertex of the 3x3 grid except the center (4).
    MT_CHECK(std::find(loopVerts.begin(), loopVerts.end(), 4) == loopVerts.end());
    MT_CHECK(std::find(loopVerts.begin(), loopVerts.end(), 8) != loopVerts.end());
    MT_CHECK(t.shellCount() == 1 && !t.shell(0).closed());
    expectReportsMatch(tri, 9, opt, "grid-2x2");
}

void testOutOfRangeRejection() {
    std::vector<mt::Index> tri = {0, 1, 9, 2, 3, 4};
    mt::Options opt;
    opt.vertexCount = 5; // index 9 is out of range; face (2,3,4) is valid
    mt::Topology strict = mt::buildTopology(tri, opt);
    MT_CHECK(!strict.buildCompleted);
    MT_CHECK(strict.issues.size() >= 1);
    MT_CHECK(strict.issues[0].code == mt::IssueCode::OutOfRange);
    MT_CHECK(strict.issues[0].index == 9);

    opt.allowInvalidFaces = true;
    mt::Topology skipped = mt::buildTopology(tri, opt);
    MT_CHECK(skipped.buildCompleted);
    MT_CHECK(skipped.acceptedFaceCount == 1);
    MT_CHECK(skipped.faceCount == 2);
    MT_CHECK(skipped.componentOfFace[0] == mt::kInvalidFace);
    MT_CHECK(skipped.componentOfFace[1] == 0);
    MT_CHECK(skipped.issues.size() == 1);
    // The accepted face (2,3,4) is a standalone triangle with one 3-vertex loop.
    MT_CHECK(skipped.loopCount() == 1);
}

void testDuplicateVertexRejection() {
    std::vector<mt::Index> tri = {0, 0, 1, 1, 2, 3};
    mt::Options strictOpt;
    strictOpt.vertexCount = 4;
    mt::Topology strict = mt::buildTopology(tri, strictOpt);
    MT_CHECK(!strict.buildCompleted);
    bool foundDup = false;
    for (const auto& issue : strict.issues)
        if (issue.code == mt::IssueCode::DuplicateVertex) foundDup = true;
    MT_CHECK(foundDup);

    mt::Options skipOpt;
    skipOpt.vertexCount = 4;
    skipOpt.allowInvalidFaces = true;
    mt::Topology skipped = mt::buildTopology(tri, skipOpt);
    MT_CHECK(skipped.buildCompleted);
    MT_CHECK(skipped.acceptedFaceCount == 1);
}

void testZeroAreaCoordinates() {
    // Collinear distinct points -> zero area.
    std::vector<double> positions = {0, 0, 0, 1, 0, 0, 2, 0, 0, 0, 1, 0};
    std::vector<mt::Index> bad = {0, 1, 2};
    mt::Options opt;
    opt.vertexCount = 4;
    opt.positions = std::span<const double>(positions.data(), positions.size());
    mt::Topology t = mt::buildTopology(bad, opt);
    MT_CHECK(!t.buildCompleted);
    MT_CHECK(t.issues.size() == 1);
    MT_CHECK(t.issues[0].code == mt::IssueCode::ZeroArea);

    std::vector<mt::Index> good = {0, 1, 3};
    mt::Topology g = mt::buildTopology(good, opt);
    MT_CHECK(g.buildCompleted);
    MT_CHECK(g.edgeCount() == 3);
}

void testInferredVertexCount() {
    // No declared V: inferred max index + 1; dangling can't be known.
    std::vector<mt::Index> tri = {0, 1, 2};
    mt::Options opt;
    mt::Topology t = mt::buildTopology(tri, opt);
    MT_CHECK(t.buildCompleted);
    MT_CHECK(t.vertexCount == 3);
    MT_CHECK(t.danglingVertices.empty());
}

// --- Randomized differential fuzz ------------------------------------------

void testRandomFuzz(uint64_t seed, int iterations) {
    std::mt19937_64 rng(seed);
    for (int iteration = 0; iteration < iterations; ++iteration) {
        const uint32_t V = 1 + uint32_t(rng() % 40);
        const uint32_t F = 1 + uint32_t(rng() % 200);
        std::vector<mt::Index> tri(size_t(3) * F);
        for (uint32_t i = 0; i < tri.size(); ++i) tri[i] = uint32_t(rng() % V);

        mt::Options opt;
        opt.vertexCount = V;
        opt.allowInvalidFaces = true;
        mt::Topology topo = mt::buildTopology(tri, opt);
        if (!topo.buildCompleted) {
            MT_CHECK_MSG(false, "fuzz build not completed");
            continue;
        }

        mt::CanonicalReport fast = mt::makeCanonicalReport(topo);
        mt::CanonicalReport ref = referenceBuild(tri, V);
        // The differential reference models topology only; issue reporting is
        // covered by the dedicated validation tests.
        fast.issues.clear();
        std::string diff;
        if (!mt::reportsEqual(ref, fast, &diff)) {
            MT_CHECK_MSG(false, "random fuzz seed=" + std::to_string(seed) +
                                    " iter=" + std::to_string(iteration) +
                                    " V=" + std::to_string(V) +
                                    " F=" + std::to_string(F) + ": " + diff);
            return;
        }
    }
}

/// Compose small structured components (grids + tetra shells + fan defects)
/// with global vertex offsets, then compare against the map reference.
void testStructuredFuzz(uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<mt::Index> tri;
    uint32_t nextVertex = 0;
    const int components = 1 + int(rng() % 6);
    for (int c = 0; c < components; ++c) {
        const int kind = int(rng() % 3);
        if (kind == 0) {
            const uint32_t gx = 1 + uint32_t(rng() % 6);
            const uint32_t gy = 1 + uint32_t(rng() % 6);
            const uint32_t w = gx + 1;
            const uint32_t base = nextVertex;
            nextVertex += w * (gy + 1);
            for (uint32_t j = 0; j < gy; ++j)
                for (uint32_t i = 0; i < gx; ++i) {
                    const uint32_t a = base + j * w + i;
                    tri.insert(tri.end(), {a, a + 1, a + w + 1,
                                           a, a + w + 1, a + w});
                }
        } else {
            const int level = int(rng() % 3); // 4,16,64 faces
            const uint32_t base = nextVertex;
            std::vector<mt::Index> local = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
            std::map<uint64_t, uint32_t> mid;
            uint32_t localNext = 4;
            auto midpoint = [&](uint32_t a, uint32_t b) {
                const uint64_t k = keyOf(a, b);
                auto it = mid.find(k);
                if (it != mid.end()) return it->second;
                const uint32_t id = localNext++;
                mid.emplace(k, id);
                return id;
            };
            for (int l = 0; l < level; ++l) {
                std::vector<mt::Index> refined;
                for (size_t f = 0; f < local.size(); f += 3) {
                    const uint32_t a = local[f], b = local[f + 1], cc = local[f + 2];
                    const uint32_t ab = midpoint(a, b), bc = midpoint(b, cc),
                                   ca = midpoint(cc, a);
                    refined.insert(refined.end(),
                                   {a, ab, ca, ab, b, bc, ca, bc, cc,
                                    ab, bc, ca});
                }
                local.swap(refined);
            }
            nextVertex += localNext;
            for (mt::Index index : local) tri.push_back(base + index);
        }
    }
    // Inject a random non-manifold fan on an existing edge.
    if (!tri.empty() && (rng() & 1)) {
        const uint32_t f = uint32_t(rng() % (tri.size() / 3));
        const uint8_t s = uint8_t(rng() % 3);
        const mt::Index a = tri[3 * f + s];
        const mt::Index b = tri[3 * f + (s + 1) % 3];
        const uint32_t fan = 1 + uint32_t(rng() % 5);
        for (uint32_t i = 0; i < fan; ++i)
            tri.insert(tri.end(), {a, b, nextVertex++});
    }
    const uint32_t V = nextVertex + uint32_t(rng() % 4); // some dangling
    mt::Options opt;
    opt.vertexCount = V;
    mt::Topology topo = mt::buildTopology(tri, opt);
    MT_CHECK(topo.buildCompleted);
    mt::CanonicalReport fast = mt::makeCanonicalReport(topo);
    mt::CanonicalReport ref = referenceBuild(tri, V);
    std::string diff;
    MT_CHECK_MSG(mt::reportsEqual(ref, fast, &diff),
                 "structured fuzz seed=" + std::to_string(seed) + ": " + diff);
}

void testCAbiAndDumpRoundTrip() {
    std::vector<mt::Index> tri = {0, 1, 2, 0, 2, 3, 0, 3, 4};
    mt_mesh_input input{};
    input.struct_size = sizeof(input);
    input.vertex_count = 5;
    input.face_count = uint32_t(tri.size() / 3);
    input.triangles = tri.data();
    input.positions = nullptr;
    input.position_count = 0;
    input.area_epsilon = 0.0;
    input.allow_invalid_faces = 0;

    uint8_t* buffer = nullptr;
    size_t length = 0;
    char* error = nullptr;
    const mt_status status =
        mt_build_canonical_dump(&input, &buffer, &length, &error);
    MT_CHECK(status == MT_OK);
    MT_CHECK(buffer != nullptr);
    MT_CHECK(length > 16);
    if (status == MT_OK) {
        std::istringstream stream(std::string(reinterpret_cast<const char*>(buffer),
                                              length));
        mt::CanonicalReport parsed;
        MT_CHECK(mt::readCanonicalDump(stream, parsed));
        mt::Options opt;
        opt.vertexCount = 5;
        mt::Topology topo = mt::buildTopology(tri, opt);
        mt::CanonicalReport expected = mt::makeCanonicalReport(topo);
        std::string diff;
        MT_CHECK(mt::reportsEqual(expected, parsed, &diff));
    }
    mt_free(buffer);
    mt_free(error);

    // Strict rejection through the C ABI.
    std::vector<mt::Index> bad = {0, 0, 1};
    mt_mesh_input badInput{};
    badInput.struct_size = sizeof(badInput);
    badInput.vertex_count = 4;
    badInput.face_count = 1;
    badInput.triangles = bad.data();
    uint8_t* badBuffer = nullptr;
    size_t badLength = 0;
    char* badError = nullptr;
    const mt_status badStatus =
        mt_build_canonical_dump(&badInput, &badBuffer, &badLength, &badError);
    MT_CHECK(badStatus == MT_VALIDATION_REJECTED);
    MT_CHECK(badError != nullptr);
    mt_free(badBuffer);
    mt_free(badError);
}

} // namespace

int main() {
    testTwoTrianglesManifold();
    testNonManifoldFan();
    testClosedTetraAndDangling();
    testTwoDisjointShells();
    testGridBoundaryLoop();
    testOutOfRangeRejection();
    testDuplicateVertexRejection();
    testZeroAreaCoordinates();
    testInferredVertexCount();
    testCAbiAndDumpRoundTrip();

    for (uint64_t seed = 1; seed <= 60; ++seed) testRandomFuzz(seed * 0x9E3779B97F4A7C15ULL, 120);
    for (uint64_t seed = 1; seed <= 40; ++seed) testStructuredFuzz(seed * 0xD1B54A32D192ED03ULL);
    testRandomFuzz(0xC0FFEE123456789ULL, 400);

    std::cout << "mt-topology tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
