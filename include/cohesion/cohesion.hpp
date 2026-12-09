#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace cohesion {

enum class ErrorCode {
    invalid_argument,
    vertex_out_of_range,
    graph_too_large,
    allocation_failure,
};

class CohesionError : public std::exception {
public:
    CohesionError(ErrorCode code, std::string message)
        : code_(code), message_(std::move(message)) {}

    const char* what() const noexcept override { return message_.c_str(); }
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
    std::string message_;
};

struct EdgeList {
    const std::uint32_t* endpoints = nullptr;
    std::size_t edge_count = 0;
    std::size_t stride = 2;
};

struct Options {
    // Invalid vertex identifiers are rejected by default.  When disabled,
    // malformed edges are counted in NormalizationStats and skipped.
    bool strict_vertex_ids = true;

    // Materialize one EdgeCohesion per normalized simple edge in Result::edges.
    // For very large graphs this option can be disabled and the batch visitor
    // supplied to analyze() can stream the same records.
    bool include_edge_results = true;

    // The initial triangle counts are recomputed after truss peeling so that
    // they do not have to coexist with the peeling work arrays.  Disable this
    // for the fastest large-batch path; trussness is always exact.
    bool include_initial_triangle_support = true;

    // Compute connected-component summaries for every core and truss level.
    bool compute_level_statistics = true;
};

struct NormalizationStats {
    std::uint64_t input_edges = 0;
    std::uint64_t ignored_self_loops = 0;
    std::uint64_t invalid_vertex_edges = 0;
    std::uint64_t duplicate_edges = 0;
    std::uint64_t unique_edges = 0;
};

struct EdgeCohesion {
    std::uint32_t u = 0;
    std::uint32_t v = 0;
    union {
        std::uint32_t triangle_support;
        std::uint32_t support;
    };
    union {
        // Highest k such that the edge belongs to the k-truss.  A k-truss
        // requires every edge to occur in at least k-2 triangles.
        std::uint32_t trussness;
        std::uint32_t level;
    };

    EdgeCohesion() : triangle_support(0), trussness(0) {}
    EdgeCohesion(std::uint32_t u_, std::uint32_t v_, std::uint32_t support_,
                 std::uint32_t trussness_)
        : u(u_), v(v_), triangle_support(support_), trussness(trussness_) {}
};

struct LevelStats {
    std::uint32_t level = 0;
    std::uint64_t vertex_count = 0;
    std::uint64_t edge_count = 0;
    std::uint64_t component_count = 0;
    std::uint64_t largest_component_vertices = 0;
    std::uint64_t largest_component_edges = 0;
};

struct Result {
    std::uint32_t vertex_count = 0;
    std::uint64_t edge_count = 0;
    std::uint64_t triangle_count = 0;
    std::uint32_t max_core = 0;
    std::uint32_t max_truss = 0;
    NormalizationStats normalization;

    // core_numbers[v] is the exact core number of vertex v, including isolated
    // vertices (which have core number zero).
    std::vector<std::uint32_t> core_numbers;

    // Ordered by canonical simple edge (min(u,v), max(u,v)).
    std::vector<EdgeCohesion> edges;

    // Levels are in ascending order.  Core levels start at zero.  Truss levels
    // start at two; level k is the k-truss (each edge occurs in >= k-2 triangles).
    std::vector<LevelStats> core_levels;
    std::vector<LevelStats> truss_levels;
};

using EdgeBatchVisitor =
    std::function<void(const EdgeCohesion* edges, std::size_t count)>;

Result analyze(std::uint32_t vertex_count, EdgeList edges,
               const Options& options = Options(),
               const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

// Destructive low-memory variant.  The endpoint buffer is normalized and
// sorted in place and remains referenced until analyze_owned returns.  It
// avoids the second full copy of a 25M-edge input table.
Result analyze_owned(std::uint32_t vertex_count, std::uint32_t* endpoints,
                     std::size_t edge_count,
                     const Options& options = Options(),
                     const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

Result analyze_owned(std::uint32_t vertex_count,
                     std::vector<std::uint32_t>& endpoints,
                     const Options& options = Options(),
                     const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

Result analyze(std::uint32_t vertex_count, const std::uint32_t* endpoints,
               std::size_t edge_count, const Options& options = Options(),
               const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

Result analyze(std::uint32_t vertex_count,
               const std::vector<std::array<std::uint32_t, 2>>& edges,
               const Options& options = Options(),
               const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

Result analyze(std::uint32_t vertex_count,
               const std::vector<std::pair<std::uint32_t, std::uint32_t>>& edges,
               const Options& options = Options(),
               const EdgeBatchVisitor& visitor = EdgeBatchVisitor());

const char* error_code_name(ErrorCode code) noexcept;

}  // namespace cohesion
