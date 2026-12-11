#pragma once

#include "gsb/bigint.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

using VertexId = std::uint32_t;
using ColorId = std::int64_t;
using Edge = std::pair<VertexId, VertexId>;

struct GraphInput {
  std::uint32_t vertexCount = 0;
  std::vector<ColorId> colors;
  std::vector<std::pair<std::int64_t, std::int64_t>> edges;
};

enum class DuplicateEdgePolicy {
  Deduplicate,
  Reject,
};

enum class SelfLoopPolicy {
  Reject,
  Remove,
};

struct LoadOptions {
  DuplicateEdgePolicy duplicateEdges = DuplicateEdgePolicy::Deduplicate;
  SelfLoopPolicy selfLoops = SelfLoopPolicy::Reject;
};

struct LoadReport {
  std::size_t inputEdgeCount = 0;
  std::size_t duplicateEdgeCount = 0;
  std::size_t selfLoopCount = 0;
  std::size_t normalizedEdgeCount = 0;
};

struct LoadResult;

class Graph {
public:
  Graph() = default;

  static LoadResult load(const GraphInput& input,
                         const LoadOptions& options = {});

  static Graph fromNormalized(std::uint32_t vertexCount,
                              std::vector<ColorId> colors,
                              std::vector<Edge> edges);

  std::uint32_t vertexCount() const { return vertexCount_; }
  const std::vector<ColorId>& colors() const { return colors_; }
  const std::vector<std::uint32_t>& colorRanks() const { return colorRanks_; }
  const std::vector<std::vector<VertexId>>& adjacency() const {
    return adjacency_;
  }
  const std::vector<Edge>& edges() const { return edges_; }

  bool hasEdge(VertexId u, VertexId v) const;

private:
  std::uint32_t vertexCount_ = 0;
  std::vector<ColorId> colors_;
  std::vector<std::uint32_t> colorRanks_;
  std::vector<std::vector<VertexId>> adjacency_;
  std::vector<Edge> edges_;
};

struct LoadResult {
  bool ok = false;
  std::string error;
  Graph graph;
  LoadReport report;
};

struct SolveOptions {
  bool useComponentDecomposition = true;
  bool useTreeCanonicalization = true;
  bool useTwinContraction = true;
  bool useCycleCanonicalization = true;
  bool useHypercubeCanonicalization = true;
  bool useGridCanonicalization = true;
  std::uint64_t searchNodeLimit = 0;
};

struct CanonicalResult {
  bool ok = false;
  std::string error;
  std::vector<VertexId> canonicalOrder;
  std::vector<VertexId> canonicalRank;
  std::vector<ColorId> canonicalColors;
  std::vector<std::uint64_t> canonicalEdges;
  BigUint automorphismOrder{1};
  std::uint64_t searchNodes = 0;
  std::uint64_t leafCount = 0;
  double elapsedSeconds = 0.0;
};

struct CompareResult {
  bool ok = false;
  bool isomorphic = false;
  std::string status;
  std::string error;
  CanonicalResult left;
  CanonicalResult right;
  std::vector<VertexId> certificate;
};

CanonicalResult canonicalize(const Graph& graph,
                             const SolveOptions& options = {});

CompareResult compareGraphs(const Graph& left,
                             const Graph& right,
                             const SolveOptions& options = {});

std::uint64_t packCanonicalEdge(VertexId leftRank, VertexId rightRank);

bool sameCanonicalForm(const CanonicalResult& left,
                       const CanonicalResult& right);

}  // namespace gsb
