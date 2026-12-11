#include "gsb/graph.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <stdexcept>

namespace gsb {

std::uint64_t packCanonicalEdge(VertexId leftRank, VertexId rightRank) {
  if (leftRank > rightRank) std::swap(leftRank, rightRank);
  return (static_cast<std::uint64_t>(leftRank) << 32) |
         static_cast<std::uint64_t>(rightRank);
}

bool Graph::hasEdge(VertexId u, VertexId v) const {
  if (u >= vertexCount_ || v >= vertexCount_) return false;
  return std::binary_search(adjacency_[u].begin(), adjacency_[u].end(), v);
}

Graph Graph::fromNormalized(std::uint32_t vertexCount,
                            std::vector<ColorId> colors,
                            std::vector<Edge> edges) {
  Graph graph;
  graph.vertexCount_ = vertexCount;
  graph.colors_ = std::move(colors);

  std::vector<ColorId> uniqueColors = graph.colors_;
  std::sort(uniqueColors.begin(), uniqueColors.end());
  uniqueColors.erase(std::unique(uniqueColors.begin(), uniqueColors.end()),
                     uniqueColors.end());
  graph.colorRanks_.resize(graph.colors_.size());
  for (std::size_t i = 0; i < graph.colors_.size(); ++i) {
    graph.colorRanks_[i] = static_cast<VertexId>(
        std::lower_bound(uniqueColors.begin(), uniqueColors.end(),
                         graph.colors_[i]) -
        uniqueColors.begin());
  }

  for (Edge& edge : edges) {
    if (edge.first > edge.second) std::swap(edge.first, edge.second);
  }
  std::sort(edges.begin(), edges.end());
  edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  graph.edges_ = std::move(edges);

  graph.adjacency_.assign(vertexCount, {});
  for (const Edge& edge : graph.edges_) {
    graph.adjacency_[edge.first].push_back(edge.second);
    graph.adjacency_[edge.second].push_back(edge.first);
  }
  for (auto& neighbors : graph.adjacency_) {
    std::sort(neighbors.begin(), neighbors.end());
    neighbors.erase(std::unique(neighbors.begin(), neighbors.end()),
                    neighbors.end());
  }
  return graph;
}

LoadResult Graph::load(const GraphInput& input, const LoadOptions& options) {
  LoadResult result;
  result.report.inputEdgeCount = input.edges.size();

  if (input.colors.size() != static_cast<std::size_t>(input.vertexCount)) {
    result.error = "color table length does not match vertex count";
    return result;
  }

  std::vector<Edge> nonLoopEdges;
  nonLoopEdges.reserve(input.edges.size());
  for (std::size_t i = 0; i < input.edges.size(); ++i) {
    const auto [rawU, rawV] = input.edges[i];
    if (rawU < 0 || rawV < 0 ||
        static_cast<std::uint64_t>(rawU) >= input.vertexCount ||
        static_cast<std::uint64_t>(rawV) >= input.vertexCount) {
      result.error = "edge " + std::to_string(i) +
                     " references an out-of-range vertex";
      return result;
    }
    VertexId u = static_cast<VertexId>(rawU);
    VertexId v = static_cast<VertexId>(rawV);
    if (u == v) {
      ++result.report.selfLoopCount;
      continue;
    }
    if (u > v) std::swap(u, v);
    nonLoopEdges.push_back({u, v});
  }

  if (result.report.selfLoopCount != 0 &&
      options.selfLoops == SelfLoopPolicy::Reject) {
    result.error = "self-loops are not allowed by the selected policy";
    return result;
  }

  std::sort(nonLoopEdges.begin(), nonLoopEdges.end());
  std::vector<Edge> uniqueEdges;
  uniqueEdges.reserve(nonLoopEdges.size());
  for (const Edge& edge : nonLoopEdges) {
    if (!uniqueEdges.empty() && uniqueEdges.back() == edge) {
      ++result.report.duplicateEdgeCount;
      continue;
    }
    uniqueEdges.push_back(edge);
  }

  if (options.duplicateEdges == DuplicateEdgePolicy::Reject &&
      result.report.duplicateEdgeCount != 0) {
    result.error = "duplicate undirected edges are not allowed by the selected policy";
    return result;
  }

  result.report.normalizedEdgeCount = uniqueEdges.size();
  result.graph = Graph::fromNormalized(
      input.vertexCount, input.colors, std::move(uniqueEdges));
  result.ok = true;
  return result;
}

bool sameCanonicalForm(const CanonicalResult& left,
                       const CanonicalResult& right) {
  if (!left.ok || !right.ok) return false;
  if (left.canonicalOrder.size() != right.canonicalOrder.size()) return false;
  if (left.canonicalColors != right.canonicalColors) return false;
  if (left.canonicalEdges != right.canonicalEdges) return false;
  return true;
}

CompareResult compareGraphs(const Graph& left,
                             const Graph& right,
                             const SolveOptions& options) {
  CompareResult result;
  result.left = canonicalize(left, options);
  result.right = canonicalize(right, options);
  if (!result.left.ok || !result.right.ok) {
    result.ok = false;
    result.error = !result.left.ok ? result.left.error : result.right.error;
    result.status = "error";
    return result;
  }

  result.ok = true;
  result.isomorphic = sameCanonicalForm(result.left, result.right);
  result.status = result.isomorphic ? "isomorphic" : "non_isomorphic";
  if (result.isomorphic) {
    const std::size_t n = left.vertexCount();
    result.certificate.resize(n);
    for (VertexId canonicalPosition = 0; canonicalPosition < n;
         ++canonicalPosition) {
      VertexId leftVertex = result.left.canonicalOrder[canonicalPosition];
      VertexId rightVertex = result.right.canonicalOrder[canonicalPosition];
      result.certificate[leftVertex] = rightVertex;
    }
  }
  return result;
}

}  // namespace gsb
