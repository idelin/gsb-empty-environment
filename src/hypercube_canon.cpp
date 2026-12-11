#include "engine_internal.hpp"

#include <bit>
#include <chrono>
#include <queue>
#include <vector>

namespace gsb {

namespace {

std::vector<int> bfsDistances(const Graph& graph, VertexId source) {
  const std::uint32_t n = graph.vertexCount();
  std::vector<int> distance(n, -1);
  std::queue<VertexId> queue;
  distance[source] = 0;
  queue.push(source);
  while (!queue.empty()) {
    VertexId vertex = queue.front();
    queue.pop();
    for (VertexId neighbor : graph.adjacency()[vertex]) {
      if (distance[neighbor] != -1) continue;
      distance[neighbor] = distance[vertex] + 1;
      queue.push(neighbor);
    }
  }
  return distance;
}

bool isPowerOfTwo(std::uint32_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

}  // namespace

CanonicalResult solveHypercube(const Graph& graph) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint32_t n = graph.vertexCount();
  if (n < 8 || !isPowerOfTwo(n)) return CanonicalResult{};

  std::uint32_t dimension = 0;
  while ((std::uint64_t(1) << dimension) < n) ++dimension;
  if ((std::uint64_t(1) << dimension) != n || dimension > 20) {
    return CanonicalResult{};
  }

  if (graph.edges().size() !=
      static_cast<std::size_t>(dimension) * n / 2) {
    return CanonicalResult{};
  }

  ColorId onlyColor = graph.colors()[0];
  for (ColorId color : graph.colors()) {
    if (color != onlyColor) return CanonicalResult{};
  }

  for (VertexId v = 0; v < n; ++v) {
    if (graph.adjacency()[v].size() != dimension) return CanonicalResult{};
  }

  const VertexId root = 0;
  const std::vector<VertexId>& rootNeighbors = graph.adjacency()[root];
  if (rootNeighbors.size() != dimension) return CanonicalResult{};

  std::vector<int> rootDistance = bfsDistances(graph, root);
  for (int distance : rootDistance) {
    if (distance < 0) return CanonicalResult{};
  }

  std::vector<std::vector<int>> axisDistance(
      dimension, std::vector<int>(n, -1));
  for (std::uint32_t i = 0; i < dimension; ++i) {
    axisDistance[i] = bfsDistances(graph, rootNeighbors[i]);
    for (int distance : axisDistance[i]) {
      if (distance < 0) return CanonicalResult{};
    }
  }

  std::vector<std::uint32_t> mask(n, 0);
  std::vector<char> seenMask(n, false);
  for (VertexId v = 0; v < n; ++v) {
    for (std::uint32_t i = 0; i < dimension; ++i) {
      int numerator = rootDistance[v] + 1 - axisDistance[i][v];
      if (numerator < 0 || numerator > 2 || numerator % 2 != 0) {
        return CanonicalResult{};
      }
      int bit = numerator / 2;
      if (bit == 1) mask[v] |= (std::uint32_t(1) << i);
    }
    if (mask[v] >= n || seenMask[mask[v]]) return CanonicalResult{};
    seenMask[mask[v]] = true;
  }

  for (const Edge& edge : graph.edges()) {
    std::uint32_t difference = mask[edge.first] ^ mask[edge.second];
    if (std::popcount(difference) != 1) return CanonicalResult{};
  }

  std::vector<VertexId> canonicalOrder(n);
  for (VertexId v = 0; v < n; ++v) canonicalOrder[mask[v]] = v;

  BigUint automorphismOrder(BigUint::power(BigUint(2), dimension));
  automorphismOrder.multiplyAssign(BigUint::factorial(dimension));

  double elapsed =
      std::chrono::duration<double>(
          std::chrono::steady_clock::now() - started)
          .count();
  return finishCanonicalResult(graph, std::move(canonicalOrder),
                               std::move(automorphismOrder),
                               dimension + 1, 1, elapsed);
}

}  // namespace gsb
