// SPDX-License-Identifier: MIT
//
// mesh_topology.hpp - Single-core, allocation-conscious triangle-mesh
// topology builder and validator for C++20.
//
// The component is pure standard C++20 (no third-party dependencies) and is
// delivered as a static library (see CMakeLists.txt).  The public API only
// exposes standard library types.
//
// Canonical edge identity is the unordered vertex pair
//   key = (uint64_t(min(a,b)) << 32) | uint32_t(max(a,b))
// so edge sets are independent of face winding and of input order.
//
// Output conventions (shared with the reference/differential harness):
//   * edge classes by incident-face count:
//       1 -> boundary edge
//       2 -> manifold interior edge
//      >=3 -> non-manifold edge
//   * boundary loops are traced on the boundary-edge graph with a
//     deterministic tie-break (smallest other endpoint).  Closed cycles are
//     canonicalized by rotating to the smallest vertex id and choosing the
//     lexicographically smaller orientation.
//   * connected shells are connected components of faces joined by a shared
//     edge.  Component ids are assigned by ascending minimum face id, and the
//     face list of every shell is stored ascending.
//   * dangling vertices are declared vertices never referenced by an
//     accepted (valid) face, reported ascending.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mt {

/// Vertex / face index type.  The compact packed adjacency word uses 29 bits
/// for the face id, which supports up to 536,870,911 faces (far beyond the
/// 10,000,000-face target).
using Index = uint32_t;
using FaceId = uint32_t;

inline constexpr Index kInvalidIndex = UINT32_MAX;
inline constexpr FaceId kInvalidFace = UINT32_MAX;
inline constexpr uint32_t kMaxPackedFace = (1u << 29) - 1u;

/// Why a face was rejected.
enum class IssueCode : uint8_t {
    OutOfRange = 0,   ///< vertex index >= Options::vertexCount
    DuplicateVertex = 1, ///< two of the three indices are equal (zero area)
    ZeroArea = 2,    ///< distinct indices but collinear/coincident positions
};

/// One rejected face / index problem.
struct FaceIssue {
    FaceId face = 0;          ///< original face id in the input triangle array
    IssueCode code = IssueCode::OutOfRange;
    uint8_t slot = 255;       ///< offending slot 0..2, 255 for a face-level issue
    Index index = 0;          ///< offending vertex index when applicable
    double area = 0.0;        ///< computed geometric area for ZeroArea issues
};

/// Construction / validation options.
struct Options {
    /// Declared number of vertices.  When 0 the engine infers
    /// max(referenced index)+1; out-of-range checks are then impossible.
    Index vertexCount = 0;

    /// Optional interleaved xyz coordinates, length >= 3*vertexCount.
    /// When present, distinct-index faces with cross-product area <=
    /// areaEpsilon are reported as ZeroArea.
    std::span<const double> positions;

    /// Area rejection threshold.  0.0 means exact zero cross product.
    double areaEpsilon = 0.0;

    /// false (default): any issue makes buildTopology() return a completed
    /// Topology with buildCompleted==false and no topology tables (strict
    /// rejection).  true: bad faces are skipped and the topology of the
    /// accepted faces is built; issues are still reported.
    bool allowInvalidFaces = false;

    bool extractBoundaryLoops = true;
    bool partitionShells = true;
};

/// Edge classification derived from the incident-face count.
enum class EdgeClass : uint8_t {
    Boundary = 1,
    Manifold = 2,
    NonManifold = 3,
};

/// Decoded occurrence of a face at one of its three local edges.
/// localEdge: 0 = (v0,v1), 1 = (v1,v2), 2 = (v2,v0).
/// direction: +1 when the face winding traverses the canonical low->high
/// endpoint order, -1 otherwise.
struct EdgeRef {
    FaceId face = 0;
    uint8_t localEdge = 0;
    int8_t direction = 1;
};

struct Topology;

/// Compact CSR-style view of one boundary loop / open boundary chain.
class LoopView {
public:
    LoopView() = default;
    LoopView(const Topology* topology, uint32_t id)
        : topology_(topology), id_(id) {}

    uint32_t id() const { return id_; }
    uint32_t vertexCount() const;
    Index vertex(uint32_t i) const;           ///< canonical cycle, no repeated end
    uint32_t edgeCount() const;
    uint32_t edgeId(uint32_t i) const;         ///< edge id in walk order
    bool closed() const;

private:
    const struct Topology* topology_ = nullptr;
    uint32_t id_ = 0;
};

/// Compact view of one connected shell.
class ShellView {
public:
    ShellView() = default;
    ShellView(const Topology* topology, uint32_t id)
        : topology_(topology), id_(id) {}

    uint32_t id() const { return id_; }      ///< canonical id, min-face ordered
    uint32_t faceCount() const;
    FaceId face(uint32_t i) const;            ///< ascending original face ids
    bool closed() const;                     ///< no boundary edge in component
    bool hasNonManifoldEdge() const;
    uint32_t boundaryEdgeCount() const;

private:
    const struct Topology* topology_ = nullptr;
    uint32_t id_ = 0;
};

/// Full topology result.  All large tables use compact flat arrays; there are
/// no per-edge heap objects.
struct Topology {
    // ---- input / validation accounting ------------------------------------
    bool buildCompleted = false;             ///< false in strict-rejection mode
    uint32_t faceCount = 0;                  ///< original triangle count
    uint32_t acceptedFaceCount = 0;
    Index vertexCount = 0;                   ///< effective declared/inferred V
    std::vector<FaceIssue> issues;

    // ---- edge-face adjacency (CSR over sorted canonical edges) -------------
    /// Sorted unique canonical edge keys, one per edge id.
    std::vector<uint64_t> edgeKeys;
    /// E+1 offsets into edgeAdj; edge e refs are [edgeOffset[e], edgeOffset[e+1]).
    std::vector<uint32_t> edgeOffset;
    /// Packed refs: word = (face<<3) | (localEdge<<1) | directionBit.
    std::vector<uint32_t> edgeAdj;
    /// EdgeClass per edge id.
    std::vector<uint8_t> edgeKind;

    /// Edge ids of boundary / non-manifold edges, ascending by edge key.
    std::vector<uint32_t> boundaryEdgeIds;
    std::vector<uint32_t> nonManifoldEdgeIds;

    // ---- boundary loops (flat storage, canonical order) --------------------
    std::vector<uint32_t> loopVertexOffset;  ///< L+1 into loopVertices
    std::vector<Index> loopVertices;         ///< canonical cycles
    std::vector<uint32_t> loopEdgeOffset;    ///< L+1 into loopEdgeIds
    std::vector<uint32_t> loopEdgeIds;       ///< edge ids in walk order
    std::vector<uint8_t> loopClosed;         ///< 1 = closed loop, 0 = open chain
    std::vector<uint32_t> closedLoopIds;     ///< ids with loopClosed != 0

    // ---- vertices ----------------------------------------------------------
    std::vector<Index> danglingVertices;     ///< ascending

    // ---- connected shells (flat CSR) --------------------------------------
    /// Component id per original face; kInvalidFace for rejected faces.
    std::vector<uint32_t> componentOfFace;
    std::vector<uint32_t> shellOffset;       ///< S+1 into shellFaces
    std::vector<FaceId> shellFaces;          ///< per shell ascending
    std::vector<uint8_t> shellClosed;
    std::vector<uint8_t> shellHasNonManifold;
    std::vector<uint32_t> shellBoundaryEdgeCount;
    std::vector<uint32_t> closedShellIds;

    // ---- diagnostics --------------------------------------------------------
    double buildSeconds = 0.0;
    size_t peakRssBytes = 0;                 ///< best-effort process peak RSS

    // ---- edge table accessors ---------------------------------------------
    uint32_t edgeCount() const { return static_cast<uint32_t>(edgeKeys.size()); }
    uint64_t edgeKey(uint32_t edge) const { return edgeKeys[edge]; }
    Index edgeLow(uint32_t edge) const {
        return static_cast<Index>(edgeKeys[edge] >> 32);
    }
    Index edgeHigh(uint32_t edge) const {
        return static_cast<Index>(edgeKeys[edge] & 0xFFFFFFFFu);
    }
    EdgeClass edgeClass(uint32_t edge) const {
        return static_cast<EdgeClass>(edgeKind[edge]);
    }
    uint32_t edgeRefCount(uint32_t edge) const {
        return edgeOffset[edge + 1] - edgeOffset[edge];
    }
    EdgeRef edgeRef(uint32_t edge, uint32_t j) const;

    // ---- loop / shell accessors -------------------------------------------
    uint32_t loopCount() const {
        return static_cast<uint32_t>(loopVertexOffset.size() == 0
                                         ? 0
                                         : loopVertexOffset.size() - 1);
    }
    LoopView loop(uint32_t id) const { return LoopView(this, id); }

    uint32_t shellCount() const {
        return static_cast<uint32_t>(shellOffset.size() == 0
                                         ? 0
                                         : shellOffset.size() - 1);
    }
    ShellView shell(uint32_t id) const { return ShellView(this, id); }
};

/// Build the full topology.  `triangles` contains 3*faceCount indices with
/// row-major layout [face*3 + slot].  Single-threaded; no global state.
Topology buildTopology(std::span<const Index> triangles,
                       const Options& options = {});

/// Pack / unpack helpers (also used by the C ABI and report layer).
inline uint32_t packEdgeRef(FaceId face, uint8_t localEdge, bool directionLowToHigh) {
    return (face << 3) | (static_cast<uint32_t>(localEdge) << 1) |
           (directionLowToHigh ? 1u : 0u);
}
inline FaceId unpackRefFace(uint32_t word) { return word >> 3; }
inline uint8_t unpackRefLocalEdge(uint32_t word) {
    return static_cast<uint8_t>((word >> 1) & 3u);
}
inline int8_t unpackRefDirection(uint32_t word) {
    return (word & 1u) ? int8_t(+1) : int8_t(-1);
}

} // namespace mt
