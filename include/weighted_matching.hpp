#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>

namespace wgm {

using i128 = __int128_t;
using u128 = __uint128_t;

enum class Mode : uint8_t {
    MaximumWeight = 0,
    MaximumCardinalityThenWeight = 1,
};

enum class Status : uint8_t {
    Ok = 0,
    InvalidArgument = 1,
    InvalidVertex = 2,
    OutOfMemory = 3,
    InternalError = 4,
};

struct InputEdge {
    std::uint32_t u;
    std::uint32_t v;
    std::int64_t weight;
};

struct MatchedEdge {
    std::uint32_t u;
    std::uint32_t v;
    std::int64_t weight;
    std::uint32_t edge_index;
};

// A node reference in the laminar blossom forest is either an original
// vertex in [0, vertex_count) or the blossom whose index is
// node - vertex_count in [0, blossom_count).
struct BlossomNode {
    std::int32_t parent;        // blossom index, -1 for a root
    std::uint32_t first_child;  // index into Certificate::children
    std::uint32_t child_count;
    std::uint32_t cardinality;  // number of original vertices in the set
    i128 dual2;                 // 2 * odd-set dual value
};

// The verifier convention used throughout this component is:
//
//   vertex_dual2[v] = 2 * y_v
//   blossom dual2[B] = 2 * z_B
//
// For every input edge e = (u,v) with effective weight w_e:
//
//   vertex_dual2[u] + vertex_dual2[v]
//     + sum_{B contains u and v} blossom dual2[B] >= 2 * w_e
//
// For a matching M, every matched edge is tight, and
//
//   2 * sum_{e in M} w_e
//     == sum_v vertex_dual2[v]
//      + sum_B (|B| - 1) * blossom dual2[B].
//
// The second scaled form avoids half-integral values.  In maximum-weight
// mode w_e is the input weight on positive edges (non-positive edges are
// irrelevant and are dominated by y=z=0).  In maximum-cardinality mode
// w_e = input_weight + cardinality_bonus, and the equality above accounts
// for exactly |M| copies of that bonus.
struct Certificate {
    std::uint32_t vertex_count = 0;
    const i128* vertex_dual2 = nullptr;

    std::uint32_t blossom_count = 0;
    const BlossomNode* blossoms = nullptr;
    const std::uint32_t* children = nullptr;
    std::uint32_t child_count = 0;

    i128 cardinality_bonus = 0;
    std::uint8_t dual_scale = 2;
};

struct Result {
    Status status = Status::Ok;
    Mode mode = Mode::MaximumWeight;

    std::uint32_t vertex_count = 0;
    std::uint32_t input_edge_count = 0;

    const MatchedEdge* matching = nullptr;
    std::uint32_t matching_size = 0;

    i128 total_weight = 0;      // exact sum of original input weights
    i128 effective_weight = 0;  // exact sum including cardinality bonus

    Certificate certificate{};

    bool ok() const noexcept { return status == Status::Ok; }
};

// Human-readable status / diagnostic helpers.
const char* status_name(Status status) noexcept;
const char* mode_name(Mode mode) noexcept;

// Exact formatting of a signed 128-bit integer.  These helpers deliberately
// avoid std::to_string because callers may use them on FFI / diagnostics
// boundaries where locale-independent decimal output is preferable.
std::string format_i128(i128 value);
std::ostream& operator<<(std::ostream& os, i128 value);

// Verifies legality, dual feasibility, tightness, and zero duality gap.
// The check is exact (128-bit integer arithmetic).  It runs in O(n + m)
// after an O(n) ancestor-sum preprocessing pass, except for the LCA queries
// which are answered with a precomputed Euler-tour RMQ table in O(1).
// If `error` is non-null it receives a concise diagnostic on failure.
bool verify_certificate(const InputEdge* edges,
                        std::uint32_t edge_count,
                        std::uint32_t vertex_count,
                        const Result& result,
                        std::string* error = nullptr);

// Reusable, allocation-free-at-solve-time solver.
//
// Construct with the maximum vertex and edge counts that will be presented.
// prepare() performs all heap allocations.  Every subsequent solve() with a
// graph no larger than those capacities performs no dynamic allocation.
//
// Invalid vertex ids are rejected before any graph storage is touched.
class MatchingSolver {
public:
    static constexpr std::uint32_t kMaxVertices = 50000;
    static constexpr std::uint32_t kMaxEdges = 250000;

    MatchingSolver();
    explicit MatchingSolver(std::uint32_t max_vertices,
                            std::uint32_t max_edges);
    ~MatchingSolver();

    MatchingSolver(const MatchingSolver&) = delete;
    MatchingSolver& operator=(const MatchingSolver&) = delete;
    MatchingSolver(MatchingSolver&&) noexcept;
    MatchingSolver& operator=(MatchingSolver&&) noexcept;

    // Allocates and touches all working storage.  May be called repeatedly;
    // calls that do not grow the capacity are allocation-free.
    Status prepare(std::uint32_t max_vertices, std::uint32_t max_edges);

    std::uint32_t max_vertices() const noexcept;
    std::uint32_t max_edges() const noexcept;
    std::size_t working_memory_bytes() const noexcept;

    // Solve in place.  The returned views remain valid until the next
    // prepare()/solve() or destruction of the solver.
    Result solve(const InputEdge* edges,
                 std::uint32_t edge_count,
                 std::uint32_t vertex_count,
                 Mode mode = Mode::MaximumWeight) noexcept;

    Result solve(const InputEdge* edges,
                 std::uint32_t edge_count,
                 std::uint32_t vertex_count,
                 Mode mode,
                 std::uint32_t* matched_edge_indices) noexcept;

private:
    struct Impl;
    Impl* impl_;
};

}  // namespace wgm
