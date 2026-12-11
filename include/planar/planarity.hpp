#pragma once

#include <cstdint>
#include <vector>

namespace planar {

using Vertex = std::uint32_t;
using Dart = std::uint32_t;
using EdgeId = std::uint32_t;

constexpr Vertex kInvalidVertex = static_cast<Vertex>(-1);
constexpr Dart kInvalidDart = static_cast<Dart>(-1);
constexpr EdgeId kInvalidEdge = static_cast<EdgeId>(-1);

struct InputEdge {
    Vertex u = 0;
    Vertex v = 0;
};

// A face boundary is a closed walk.  The darts in a ring are consecutive:
// head(darts[i]) == tail(darts[i + 1]) and the last head is the first tail.
// An isolated vertex has an empty dart list and a single vertex in
// isolated_vertex instead.
struct FaceRing {
    std::vector<Dart> darts;
    Vertex isolated_vertex = kInvalidVertex;
};

struct Face {
    // A disconnected embedding has one global outer face.  It may contain one
    // boundary ring per connected component, so a face is a set of rings.
    std::vector<FaceRing> rings;
};

// Compact representation of the rotation system and the faces.  Dart 2*e is
// u->v and dart 2*e+1 is v->u for InputEdge e={u,v}.
struct PlanarEmbedding {
    Vertex vertex_count = 0;
    EdgeId edge_count = 0;
    std::uint32_t component_count = 0;

    // rotation_next[d] is the next dart in clockwise order at tail(d).
    std::vector<Dart> rotation_next;
    // rotation_first[v] is any dart at v; kInvalidDart for isolated vertices.
    std::vector<Dart> rotation_first;

    // Faces are represented as a CSR of rings, and rings as a CSR of darts.
    std::vector<std::uint32_t> face_ring_begin;
    std::vector<std::uint32_t> ring_dart_begin;
    std::vector<Dart> ring_darts;
    std::vector<Vertex> ring_isolated_vertex;

    // For every primal edge e, the two incident faces.  A bridge has equal
    // entries; a self-loop normally has two different entries.
    std::vector<std::uint32_t> edge_face_left;
    std::vector<std::uint32_t> edge_face_right;

    std::uint32_t face_count = 0;
};

struct CertificatePath {
    Vertex a = 0;
    Vertex b = 0;
    // Original edge ids forming the path between a and b.
    std::vector<EdgeId> edges;
};

enum class CertificateKind : std::uint8_t {
    None,
    K5,
    K33,
};

struct KuratowskiCertificate {
    CertificateKind kind = CertificateKind::None;
    std::vector<Vertex> core_vertices;
    // For K33, these are the two bipartition sides.  For K5, side_a contains
    // all five core vertices and side_b is empty.
    std::vector<Vertex> side_a;
    std::vector<Vertex> side_b;
    std::vector<CertificatePath> paths;
    // Union of paths.edges, sorted and unique.  This is the independently
    // verifiable Kuratowski subdivision edge set.
    std::vector<EdgeId> edge_ids;

    [[nodiscard]] bool valid() const {
        return kind != CertificateKind::None && !paths.empty();
    }
};

struct Result {
    bool planar = false;
    PlanarEmbedding embedding;
    KuratowskiCertificate certificate;
};

// The input may contain loops, parallel edges, isolated vertices, bridges,
// and disconnected components.  Vertex ids must be in [0, vertex_count).
Result analyze(Vertex vertex_count, const std::vector<InputEdge>& edges,
               bool build_certificate = true);

// A lighter entry point used by benchmarks when only the decision is needed.
bool is_planar(Vertex vertex_count, const std::vector<InputEdge>& edges);

}  // namespace planar
