// SPDX-License-Identifier: MIT
//
// Fast triangle-mesh topology engine.
//
// Pipeline (single threaded, compact flat arrays):
//   1. Validate indices / degeneracy, optionally skip rejected faces.
//   2. Emit one canonical 64-bit edge key per triangle local edge.
//   3. LSD radix-sort the occurrence permutation (4 x 16-bit passes).
//   4. Group sorted occurrences into a CSR edge-face adjacency table and
//      pack (face, local edge, orientation) into each adjacency word.
//   5. Classify edges, trace deterministic boundary loops/chains.
//   6. Union-find face connectivity over shared edges and canonicalize
//      shell ids by ascending minimum face.
//   7. Collect dangling vertices.

#include "mesh_topology/mesh_topology.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/resource.h>
#else
#include <sys/resource.h>
#endif

namespace mt {

namespace {

constexpr uint8_t kLocalEdgeA[3] = {0, 1, 2}; // directed start slot per local edge
constexpr uint8_t kLocalEdgeB[3] = {1, 2, 0}; // directed end slot per local edge

double nowSeconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

size_t processPeakRssBytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    // Darwin reports ru_maxrss in bytes.
    return static_cast<size_t>(usage.ru_maxrss);
#else
    // Linux reports ru_maxrss in kilobytes.
    return static_cast<size_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

size_t processCurrentRssBytes() {
#if defined(__APPLE__)
    mach_task_basic_info_data_t info {};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return static_cast<size_t>(info.resident_size);
    }
    return 0;
#else
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
    return static_cast<size_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

void rssTrace(const char* phase) {
    if (std::getenv("MT_RSS_TRACE") == nullptr) return;
    std::fprintf(stderr, "[rss] %-28s current=%lluMiB peak=%lluMiB\n", phase,
                 static_cast<unsigned long long>(
                     processCurrentRssBytes() / (1024ull * 1024ull)),
                 static_cast<unsigned long long>(
                     processPeakRssBytes() / (1024ull * 1024ull)));
}

inline uint64_t makeKey(Index a, Index b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
}

/// Order edge tokens by canonical key (low endpoint, high endpoint).
///
/// Hybrid two-level grouping that exploits mesh degree locality:
///   1. counting-partition tokens by their low endpoint (one linear pass);
///   2. inside each low-endpoint bucket, sort by high endpoint.  Small
///      buckets use insertion sort; large (pathological high-degree) buckets
///      fall back to std::sort, so the algorithm stays correct for arbitrary
///      triangle soups.
/// After the call `tokens` holds the (lo,hi)-ordered tokens and `work` holds
/// the old token buffer (the caller releases it).  Returns the number of
/// unique canonical edges.
template <class EndpointsOfToken>
uint32_t groupTokensByEdge(std::vector<uint32_t>& tokens,
                          std::vector<uint32_t>& work,
                          uint32_t vertexCount,
                          EndpointsOfToken endpointsOfToken) {
    const uint32_t count = static_cast<uint32_t>(tokens.size());

    std::vector<uint32_t> countLow(vertexCount, 0);
    for (uint32_t token : tokens) {
        const auto [a, b] = endpointsOfToken(token);
        ++countLow[std::min(a, b)];
    }

    std::vector<uint32_t> offsetLow(vertexCount + 1, 0);
    for (uint32_t v = 0; v < vertexCount; ++v) {
        offsetLow[v + 1] = offsetLow[v] + countLow[v];
    }
    for (uint32_t v = 0; v < vertexCount; ++v) {
        countLow[v] = offsetLow[v]; // reuse as the scatter cursor
    }

    work.resize(count);
    for (uint32_t token : tokens) {
        const auto [a, b] = endpointsOfToken(token);
        const uint32_t low = std::min(a, b);
        work[countLow[low]++] = token;
    }
    // Scatter cursor no longer needed; release before bucket sorting.
    std::vector<uint32_t>().swap(countLow);

    auto highOf = [&](uint32_t token) -> Index {
        const auto [a, b] = endpointsOfToken(token);
        return std::max(a, b);
    };

    for (uint32_t v = 0; v < vertexCount; ++v) {
        const uint32_t begin = offsetLow[v];
        const uint32_t end = offsetLow[v + 1];
        const uint32_t length = end - begin;
        if (length <= 1) continue;
        if (length <= 32) {
            for (uint32_t i = begin + 1; i < end; ++i) {
                const uint32_t pivot = work[i];
                const Index pivotHigh = highOf(pivot);
                uint32_t j = i;
                while (j > begin && highOf(work[j - 1]) > pivotHigh) {
                    work[j] = work[j - 1];
                    --j;
                }
                work[j] = pivot;
            }
        } else {
            std::sort(work.begin() + begin, work.begin() + end,
                      [&](uint32_t x, uint32_t y) {
                          return highOf(x) < highOf(y);
                      });
        }
    }

    tokens.swap(work);

    uint32_t edgeCount = 1;
    const auto [firstA, firstB] = endpointsOfToken(tokens[0]);
    uint64_t previous =
        makeKey(std::min(firstA, firstB), std::max(firstA, firstB));
    for (uint32_t i = 1; i < count; ++i) {
        const auto [a, b] = endpointsOfToken(tokens[i]);
        const uint64_t key = makeKey(std::min(a, b), std::max(a, b));
        if (key != previous) {
            previous = key;
            ++edgeCount;
        }
    }
    return edgeCount;
}

struct Trail {
    std::vector<Index> vertices;
    std::vector<uint32_t> edgeIds;
    bool closed = false;
};

/// Canonicalize a traced trail into deterministic flat storage.  Returns the
/// canonical vertex cycle/chain and the matching edge id order.
Trail canonicalizeTrail(Trail trail) {
    if (trail.vertices.empty()) return trail;

    if (trail.closed && trail.vertices.size() >= 3) {
        const size_t k = trail.vertices.size();
        size_t pivot = 0;
        for (size_t i = 1; i < k; ++i) {
            if (trail.vertices[i] < trail.vertices[pivot]) pivot = i;
        }

        std::vector<Index> forwardVertices(k);
        std::vector<uint32_t> forwardEdges(k);
        for (size_t i = 0; i < k; ++i) {
            forwardVertices[i] = trail.vertices[(pivot + i) % k];
            forwardEdges[i] = trail.edgeIds[(pivot + i) % k];
        }

        std::vector<Index> reverseVertices(k);
        std::vector<uint32_t> reverseEdges(k);
        for (size_t i = 0; i < k; ++i) {
            reverseVertices[i] = trail.vertices[(pivot + k - i) % k];
            // Edge leaving vertex at position (pivot - i) backwards is the
            // original edge with index (pivot - 1 - i) mod k.
            reverseEdges[i] = trail.edgeIds[(pivot + k - 1 - i) % k];
        }

        if (reverseVertices < forwardVertices) {
            trail.vertices = std::move(reverseVertices);
            trail.edgeIds = std::move(reverseEdges);
        } else {
            trail.vertices = std::move(forwardVertices);
            trail.edgeIds = std::move(forwardEdges);
        }
        return trail;
    }

    // Open chain: orient from the smaller endpoint.
    if (trail.vertices.size() >= 2 &&
        trail.vertices.front() > trail.vertices.back()) {
        std::reverse(trail.vertices.begin(), trail.vertices.end());
        std::reverse(trail.edgeIds.begin(), trail.edgeIds.end());
    }
    trail.closed = false;
    return trail;
}

} // namespace

EdgeRef Topology::edgeRef(uint32_t edge, uint32_t j) const {
    const uint32_t word = edgeAdj[edgeOffset[edge] + j];
    const uint8_t slot = unpackRefLocalEdge(word);
    return EdgeRef{unpackRefFace(word), slot, unpackRefDirection(word)};
}

uint32_t LoopView::vertexCount() const {
    return topology_->loopVertexOffset[id_ + 1] - topology_->loopVertexOffset[id_];
}

Index LoopView::vertex(uint32_t i) const {
    return topology_->loopVertices[topology_->loopVertexOffset[id_] + i];
}

uint32_t LoopView::edgeCount() const {
    return topology_->loopEdgeOffset[id_ + 1] - topology_->loopEdgeOffset[id_];
}

uint32_t LoopView::edgeId(uint32_t i) const {
    return topology_->loopEdgeIds[topology_->loopEdgeOffset[id_] + i];
}

bool LoopView::closed() const { return topology_->loopClosed[id_] != 0; }

uint32_t ShellView::faceCount() const {
    return topology_->shellOffset[id_ + 1] - topology_->shellOffset[id_];
}

FaceId ShellView::face(uint32_t i) const {
    return topology_->shellFaces[topology_->shellOffset[id_] + i];
}

bool ShellView::closed() const { return topology_->shellClosed[id_] != 0; }

bool ShellView::hasNonManifoldEdge() const {
    return topology_->shellHasNonManifold[id_] != 0;
}

uint32_t ShellView::boundaryEdgeCount() const {
    return topology_->shellBoundaryEdgeCount[id_];
}

Topology buildTopology(std::span<const Index> triangles, const Options& options) {
    const double started = nowSeconds();
    Topology result;

    const uint32_t faceCount = static_cast<uint32_t>(triangles.size() / 3);
    result.faceCount = faceCount;

    // ------------------------------------------------------------------
    // 1. Validation
    // ------------------------------------------------------------------
    Index vertexCount = options.vertexCount;
    if (vertexCount == 0) {
        // No declared vertex count: infer V = max referenced index + 1.
        Index maxReferenced = 0;
        for (uint32_t f = 0; f < faceCount; ++f) {
            for (uint8_t slot = 0; slot < 3; ++slot) {
                maxReferenced = std::max(maxReferenced,
                                         triangles[size_t(3) * f + slot]);
            }
        }
        vertexCount = maxReferenced + 1;
    }
    result.vertexCount = vertexCount;

    std::vector<FaceIssue> issues;
    std::vector<uint8_t> faceActive;
    std::vector<FaceId> acceptedFaces;
    const bool havePositions =
        options.positions.size() >= size_t(3) * vertexCount;

    if (!options.allowInvalidFaces) {
        // Strict mode: collect every problem, reject the whole build.
        for (uint32_t f = 0; f < faceCount; ++f) {
            const Index v[3] = {triangles[size_t(3) * f],
                                triangles[size_t(3) * f + 1],
                                triangles[size_t(3) * f + 2]};
            bool outOfRange = false;
            for (uint8_t slot = 0; slot < 3; ++slot) {
                if (options.vertexCount != 0 && v[slot] >= options.vertexCount) {
                    issues.push_back(FaceIssue{f, IssueCode::OutOfRange, slot,
                                               v[slot], 0.0});
                    outOfRange = true;
                }
            }
            const bool duplicate = v[0] == v[1] || v[1] == v[2] || v[0] == v[2];
            if (duplicate) {
                Index repeated = v[0];
                if (v[1] == v[0] || v[1] == v[2]) repeated = v[1];
                issues.push_back(FaceIssue{f, IssueCode::DuplicateVertex, 255,
                                           repeated, 0.0});
            } else if (havePositions && !outOfRange) {
                const double* p0 = &options.positions[size_t(3) * v[0]];
                const double* p1 = &options.positions[size_t(3) * v[1]];
                const double* p2 = &options.positions[size_t(3) * v[2]];
                const double ux = p1[0] - p0[0];
                const double uy = p1[1] - p0[1];
                const double uz = p1[2] - p0[2];
                const double vx = p2[0] - p0[0];
                const double vy = p2[1] - p0[1];
                const double vz = p2[2] - p0[2];
                const double cx = uy * vz - uz * vy;
                const double cy = uz * vx - ux * vz;
                const double cz = ux * vy - uy * vx;
                const double area = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
                if (area <= options.areaEpsilon) {
                    issues.push_back(FaceIssue{f, IssueCode::ZeroArea, 255, 0,
                                               area});
                }
            }
        }
        if (!issues.empty()) {
            result.issues = std::move(issues);
            result.buildSeconds = nowSeconds() - started;
            result.peakRssBytes = processPeakRssBytes();
            return result;
        }
    } else {
        // Skip-invalid mode: validate per face and keep the accepted subset.
        faceActive.assign(faceCount, 0);
        for (uint32_t f = 0; f < faceCount; ++f) {
            const Index v[3] = {triangles[size_t(3) * f],
                                triangles[size_t(3) * f + 1],
                                triangles[size_t(3) * f + 2]};
            bool bad = false;
            bool outOfRange = false;
            for (uint8_t slot = 0; slot < 3; ++slot) {
                if (options.vertexCount != 0 && v[slot] >= options.vertexCount) {
                    issues.push_back(FaceIssue{f, IssueCode::OutOfRange, slot,
                                               v[slot], 0.0});
                    bad = true;
                    outOfRange = true;
                }
            }
            const bool duplicate = v[0] == v[1] || v[1] == v[2] || v[0] == v[2];
            if (duplicate) {
                Index repeated = v[0];
                if (v[1] == v[0] || v[1] == v[2]) repeated = v[1];
                issues.push_back(FaceIssue{f, IssueCode::DuplicateVertex, 255,
                                           repeated, 0.0});
                bad = true;
            } else if (havePositions && !outOfRange) {
                const double* p0 = &options.positions[size_t(3) * v[0]];
                const double* p1 = &options.positions[size_t(3) * v[1]];
                const double* p2 = &options.positions[size_t(3) * v[2]];
                const double ux = p1[0] - p0[0];
                const double uy = p1[1] - p0[1];
                const double uz = p1[2] - p0[2];
                const double vx = p2[0] - p0[0];
                const double vy = p2[1] - p0[1];
                const double vz = p2[2] - p0[2];
                const double cx = uy * vz - uz * vy;
                const double cy = uz * vx - ux * vz;
                const double cz = ux * vy - uy * vx;
                const double area = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
                if (area <= options.areaEpsilon) {
                    issues.push_back(FaceIssue{f, IssueCode::ZeroArea, 255, 0,
                                               area});
                    bad = true;
                }
            }
            if (!bad) {
                faceActive[f] = 1;
                acceptedFaces.push_back(f);
            }
        }
    }

    const bool allFacesValid = issues.empty();
    const uint32_t acceptedCount =
        allFacesValid ? faceCount : static_cast<uint32_t>(acceptedFaces.size());
    result.acceptedFaceCount = acceptedCount;
    result.issues = std::move(issues);

    if (acceptedCount == 0) {
        result.buildCompleted = true;
        result.vertexCount = vertexCount;
        result.componentOfFace.assign(faceCount, kInvalidFace);
        // No accepted face references any declared vertex: every vertex is
        // dangling.
        result.danglingVertices.resize(vertexCount);
        std::iota(result.danglingVertices.begin(),
                 result.danglingVertices.end(), Index{0});
        if (options.partitionShells) {
            result.shellOffset.assign(1, 0);
            result.shellClosed.clear();
            result.shellHasNonManifold.clear();
            result.shellBoundaryEdgeCount.clear();
            result.closedShellIds.clear();
        }
        if (options.extractBoundaryLoops) {
            result.loopVertexOffset.assign(1, 0);
            result.loopEdgeOffset.assign(1, 0);
            result.loopClosed.clear();
            result.closedLoopIds.clear();
        }
        result.buildSeconds = nowSeconds() - started;
        result.peakRssBytes = processPeakRssBytes();
        return result;
    }

    // Resolve an accepted-ordinal face id back to the original input face.
    auto originalFace = [&](uint32_t acceptedOrdinal) -> FaceId {
        return allFacesValid ? acceptedOrdinal : acceptedFaces[acceptedOrdinal];
    };
    auto triangleVertex = [&](FaceId f, uint8_t slot) -> Index {
        return triangles[size_t(3) * f + slot];
    };
    rssTrace("validated");

    // ------------------------------------------------------------------
    // 2. Tokenize occurrences and group by canonical edge key.
    //    token = (acceptedOrdinal << 2) | localEdge; endpoints/keys are
    //    derived from the triangle buffer on demand (no 64-bit key array).
    // ------------------------------------------------------------------
    const uint32_t occurrenceCount = acceptedCount * 3u;
    auto endpointsOfToken = [&](uint32_t token) -> std::pair<Index, Index> {
        const uint32_t k = token >> 2;
        const uint8_t slot = static_cast<uint8_t>(token & 3u);
        const FaceId f = originalFace(k);
        return {triangleVertex(f, kLocalEdgeA[slot]),
                triangleVertex(f, kLocalEdgeB[slot])};
    };
    auto keyOfToken = [&](uint32_t token) -> uint64_t {
        const auto [a, b] = endpointsOfToken(token);
        return makeKey(a, b);
    };

    std::vector<uint32_t> tokens(occurrenceCount);
    for (uint32_t k = 0; k < acceptedCount; ++k) {
        tokens[size_t(3) * k + 0] = (k << 2) | 0u;
        tokens[size_t(3) * k + 1] = (k << 2) | 1u;
        tokens[size_t(3) * k + 2] = (k << 2) | 2u;
    }

    const double profileSortStart = nowSeconds();
    std::vector<uint32_t> groupWork(occurrenceCount);
    const uint32_t edgeCount =
        groupTokensByEdge(tokens, groupWork, vertexCount, endpointsOfToken);
    const double profileSortSeconds = nowSeconds() - profileSortStart;
    rssTrace("group-sorted");
    // groupWork now owns the pre-grouping token buffer; release it.
    std::vector<uint32_t>().swap(groupWork);

    // Build CSR offsets and sorted canonical edge keys from the ordered
    // tokens.  Outputs are allocated after the scratch buffer is freed to
    // keep the peak working set low.
    std::vector<uint32_t> edgeOffset(edgeCount + 1);
    std::vector<uint64_t> edgeKeys(edgeCount);
    edgeOffset[0] = 0;
    uint32_t outputEdge = 0;
    uint64_t currentKey = keyOfToken(tokens[0]);
    edgeKeys[0] = currentKey;
    for (uint32_t i = 1; i < occurrenceCount; ++i) {
        const uint64_t key = keyOfToken(tokens[i]);
        if (key != currentKey) {
            ++outputEdge;
            edgeOffset[outputEdge] = i;
            edgeKeys[outputEdge] = key;
            currentKey = key;
        }
    }
    edgeOffset[edgeCount] = occurrenceCount;
    rssTrace("offsets-built");

    // Replace sorted tokens with packed self-contained edge refs.
    for (uint32_t i = 0; i < occurrenceCount; ++i) {
        const uint32_t token = tokens[i];
        const uint32_t k = token >> 2;
        const uint8_t slot = static_cast<uint8_t>(token & 3u);
        const FaceId f = originalFace(k);
        const Index a = triangleVertex(f, kLocalEdgeA[slot]);
        const Index b = triangleVertex(f, kLocalEdgeB[slot]);
        const Index low = std::min(a, b);
        const bool directionLowToHigh = (a == low);
        tokens[i] = packEdgeRef(f, slot, directionLowToHigh);
    }
    result.edgeKeys = std::move(edgeKeys);
    result.edgeOffset = std::move(edgeOffset);
    result.edgeAdj = std::move(tokens);
    const std::vector<uint32_t>& edgeOffsetOut = result.edgeOffset;
    const std::vector<uint32_t>& edgeAdjOut = result.edgeAdj;
    rssTrace("edge-table-packed");
    if (std::getenv("MT_PROFILE") != nullptr) {
        std::fprintf(stderr, "[profile] group_sort=%.3fs edges=%u\n",
                     profileSortSeconds, edgeCount);
    }
    const double profileTableEnd = nowSeconds();

    // ------------------------------------------------------------------
    // 5. Edge classification and canonical edge-id lists.
    // ------------------------------------------------------------------
    std::vector<uint8_t> edgeKind(edgeCount);
    result.boundaryEdgeIds.clear();
    result.nonManifoldEdgeIds.clear();
    for (uint32_t e = 0; e < edgeCount; ++e) {
        const uint32_t incidence = edgeOffsetOut[e + 1] - edgeOffsetOut[e];
        if (incidence == 1) {
            edgeKind[e] = static_cast<uint8_t>(EdgeClass::Boundary);
            result.boundaryEdgeIds.push_back(e);
        } else if (incidence == 2) {
            edgeKind[e] = static_cast<uint8_t>(EdgeClass::Manifold);
        } else {
            edgeKind[e] = static_cast<uint8_t>(EdgeClass::NonManifold);
            result.nonManifoldEdgeIds.push_back(e);
        }
    }
    result.edgeKind = std::move(edgeKind);
    rssTrace("classified");

    // ------------------------------------------------------------------
    // 6. Dangling vertices (declared vertices not used by accepted faces).
    // ------------------------------------------------------------------
    std::vector<uint8_t> usedVertex(vertexCount, 0);
    for (uint32_t e = 0; e < edgeCount; ++e) {
        usedVertex[static_cast<size_t>(result.edgeKeys[e] >> 32)] = 1;
        usedVertex[static_cast<size_t>(result.edgeKeys[e] & 0xFFFFFFFFu)] = 1;
    }
    for (Index v = 0; v < vertexCount; ++v) {
        if (!usedVertex[v]) result.danglingVertices.push_back(v);
    }
    std::vector<uint8_t>().swap(usedVertex);
    const double profileDanglingEnd = nowSeconds();
    rssTrace("dangling");

    // ------------------------------------------------------------------
    // 7. Boundary loop / chain extraction with deterministic tie-break.
    // ------------------------------------------------------------------
    if (options.extractBoundaryLoops && !result.boundaryEdgeIds.empty()) {
        const uint32_t boundaryCount =
            static_cast<uint32_t>(result.boundaryEdgeIds.size());

        std::vector<uint32_t> boundaryDegree(vertexCount, 0);
        for (uint32_t e : result.boundaryEdgeIds) {
            ++boundaryDegree[result.edgeLow(e)];
            ++boundaryDegree[result.edgeHigh(e)];
        }
        std::vector<uint32_t> boundaryVertexOffset(vertexCount + 1, 0);
        for (Index v = 0; v < vertexCount; ++v) {
            boundaryVertexOffset[v + 1] =
                boundaryVertexOffset[v] + boundaryDegree[v];
        }
        // Reuse degree array as the fill cursor starting at each offset.
        for (Index v = 0; v < vertexCount; ++v) {
            boundaryDegree[v] = boundaryVertexOffset[v];
        }
        std::vector<uint32_t> boundaryIncidences(2u * boundaryCount);
        for (uint32_t e : result.boundaryEdgeIds) {
            const Index lo = result.edgeLow(e);
            const Index hi = result.edgeHigh(e);
            boundaryIncidences[boundaryDegree[lo]++] = e;
            boundaryIncidences[boundaryDegree[hi]++] = e;
        }
        // Degree/cursor array is no longer needed; the offset array drives
        // the walk.
        std::vector<uint32_t>().swap(boundaryDegree);
        std::vector<uint8_t> edgeVisited(edgeCount, 0);

        auto otherEndpoint = [&](uint32_t e, Index at) -> Index {
            return result.edgeLow(e) == at ? result.edgeHigh(e)
                                           : result.edgeLow(e);
        };

        std::vector<Trail> trails;
        trails.reserve(boundaryCount);

        for (uint32_t startEdge : result.boundaryEdgeIds) {
            if (edgeVisited[startEdge]) continue;
            edgeVisited[startEdge] = 1;

            Trail trail;
            const Index startVertex = result.edgeLow(startEdge);
            Index currentVertex = result.edgeHigh(startEdge);
            uint32_t incomingEdge = startEdge;
            trail.vertices.push_back(startVertex);
            trail.vertices.push_back(currentVertex);
            trail.edgeIds.push_back(startEdge);
            bool closed = false;

            uint64_t steps = 0;
            const uint64_t maxSteps = uint64_t{2} * boundaryCount + 16;
            while (steps++ < maxSteps) {
                uint32_t bestEdge = kInvalidFace;
                Index bestOther = kInvalidIndex;
                for (uint32_t p = boundaryVertexOffset[currentVertex];
                     p < boundaryVertexOffset[currentVertex + 1]; ++p) {
                    const uint32_t candidate = boundaryIncidences[p];
                    if (candidate == incomingEdge || edgeVisited[candidate]) {
                        continue;
                    }
                    const Index other = otherEndpoint(candidate, currentVertex);
                    if (other < bestOther) {
                        bestOther = other;
                        bestEdge = candidate;
                    }
                }
                if (bestEdge == kInvalidFace) break;

                edgeVisited[bestEdge] = 1;
                trail.edgeIds.push_back(bestEdge);
                if (bestOther == startVertex) {
                    closed = true;
                    break;
                }
                trail.vertices.push_back(bestOther);
                incomingEdge = bestEdge;
                currentVertex = bestOther;
            }
            trail.closed = closed;
            trails.push_back(canonicalizeTrail(std::move(trail)));
        }

        // Deterministic global order: lexicographic canonical vertex cycle.
        std::vector<uint32_t> order(trails.size());
        std::iota(order.begin(), order.end(), uint32_t{0});
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (trails[a].vertices != trails[b].vertices) {
                return trails[a].vertices < trails[b].vertices;
            }
            return trails[a].closed > trails[b].closed;
        });

        result.loopVertexOffset.push_back(0);
        result.loopEdgeOffset.push_back(0);
        for (uint32_t id : order) {
            const Trail& trail = trails[id];
            for (Index v : trail.vertices) result.loopVertices.push_back(v);
            for (uint32_t e : trail.edgeIds) result.loopEdgeIds.push_back(e);
            result.loopClosed.push_back(trail.closed ? 1u : 0u);
            result.loopVertexOffset.push_back(
                static_cast<uint32_t>(result.loopVertices.size()));
            result.loopEdgeOffset.push_back(
                static_cast<uint32_t>(result.loopEdgeIds.size()));
            if (trail.closed) {
                result.closedLoopIds.push_back(
                    static_cast<uint32_t>(result.loopClosed.size() - 1));
            }
        }
    }
    rssTrace("loops-done");
    const double profileLoopEnd = nowSeconds();

    // ------------------------------------------------------------------
    // 8. Connected shells via union-find over shared edges.
    // ------------------------------------------------------------------
    if (options.partitionShells) {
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
        auto unite = [&](FaceId a, FaceId b) {
            int32_t ra = findRoot(static_cast<int32_t>(a));
            int32_t rb = findRoot(static_cast<int32_t>(b));
            if (ra == rb) return;
            // Negative values store -component size; union by size.
            if (dsu[ra] > dsu[rb]) std::swap(ra, rb);
            dsu[ra] += dsu[rb];
            dsu[rb] = ra;
        };

        for (uint32_t e = 0; e < edgeCount; ++e) {
            const uint32_t begin = edgeOffsetOut[e];
            const uint32_t end = edgeOffsetOut[e + 1];
            if (begin == end) continue;
            const FaceId firstFace = unpackRefFace(edgeAdjOut[begin]);
            for (uint32_t j = begin + 1; j < end; ++j) {
                unite(firstFace, unpackRefFace(edgeAdjOut[j]));
            }
        }

        std::vector<uint32_t> componentOfFace(faceCount, kInvalidFace);
        uint32_t shellCount = 0;
        // Pass 1: assign canonical cid per DSU root, storing it in the root
        // slot of componentOfFace (root ids are face indices).  Scanning
        // faces ascending makes cid order follow ascending minimum face.
        for (uint32_t f = 0; f < faceCount; ++f) {
            const bool active = allFacesValid || faceActive[f] != 0;
            if (!active) continue;
            const uint32_t root =
                static_cast<uint32_t>(findRoot(static_cast<int32_t>(f)));
            if (componentOfFace[root] == kInvalidFace) {
                componentOfFace[root] = shellCount++;
            }
        }
        std::vector<uint32_t> shellCountFaces(shellCount, 0);
        // Pass 2: resolve each active face to the cid stored at its root and
        // count shell sizes in the same scan.
        for (uint32_t f = 0; f < faceCount; ++f) {
            const bool active = allFacesValid || faceActive[f] != 0;
            if (!active) continue;
            const uint32_t root =
                static_cast<uint32_t>(findRoot(static_cast<int32_t>(f)));
            componentOfFace[f] = componentOfFace[root];
            ++shellCountFaces[componentOfFace[f]];
        }
        // DSU is no longer needed; release its F-word buffer before the
        // shell face CSR is allocated (same size class, so the allocator can
        // recycle it).
        std::vector<int32_t>().swap(dsu);

        result.shellOffset.assign(shellCount + 1, 0);
        for (uint32_t c = 0; c < shellCount; ++c) {
            result.shellOffset[c + 1] =
                result.shellOffset[c] + shellCountFaces[c];
        }
        result.shellFaces.resize(acceptedCount);
        // Reuse the count array as the per-shell fill cursor.
        for (uint32_t c = 0; c < shellCount; ++c) {
            shellCountFaces[c] = result.shellOffset[c];
        }
        for (uint32_t f = 0; f < faceCount; ++f) {
            const uint32_t c = componentOfFace[f];
            if (c == kInvalidFace) continue;
            result.shellFaces[shellCountFaces[c]++] = f;
        }

        result.shellClosed.assign(shellCount, 1);
        result.shellHasNonManifold.assign(shellCount, 0);
        result.shellBoundaryEdgeCount.assign(shellCount, 0);
        for (uint32_t e = 0; e < edgeCount; ++e) {
            const FaceId representativeFace =
                unpackRefFace(edgeAdjOut[edgeOffsetOut[e]]);
            const uint32_t c = componentOfFace[representativeFace];
            if (c == kInvalidFace) continue;
            const EdgeClass kind = static_cast<EdgeClass>(result.edgeKind[e]);
            if (kind == EdgeClass::Boundary) {
                ++result.shellBoundaryEdgeCount[c];
            } else if (kind == EdgeClass::NonManifold) {
                result.shellHasNonManifold[c] = 1;
            }
        }
        for (uint32_t c = 0; c < shellCount; ++c) {
            result.shellClosed[c] =
                result.shellBoundaryEdgeCount[c] == 0 ? 1u : 0u;
            if (result.shellClosed[c]) result.closedShellIds.push_back(c);
        }

        result.componentOfFace = std::move(componentOfFace);
        std::vector<uint32_t>().swap(shellCountFaces);
    }
    rssTrace("shells-done");
    const double profileShellEnd = nowSeconds();
    if (std::getenv("MT_PROFILE") != nullptr) {
        const double sortEnd = profileSortStart + profileSortSeconds;
        std::fprintf(stderr,
                     "[profile] pre_sort=%.3f sort=%.3f group_pack=%.3f "
                     "class_dangle=%.3f loops=%.3f shells=%.3f total=%.3f\n",
                     profileSortStart - started, profileSortSeconds,
                     profileTableEnd - sortEnd,
                     profileDanglingEnd - profileTableEnd,
                     profileLoopEnd - profileDanglingEnd,
                     profileShellEnd - profileLoopEnd,
                     profileShellEnd - started);
    }

    result.buildCompleted = true;
    result.buildSeconds = nowSeconds() - started;
    result.peakRssBytes = processPeakRssBytes();
    return result;
}

} // namespace mt
