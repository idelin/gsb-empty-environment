#include "engine_internal.hpp"

#include <algorithm>
#include <chrono>
#include <queue>
#include <vector>

namespace gsb {

namespace {

std::vector<int> gridBfs(const Graph& graph, VertexId source) {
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

}  // namespace

CanonicalResult solveGrid(const Graph& graph) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint32_t n = graph.vertexCount();
  if (n < 4) return CanonicalResult{};

  ColorId onlyColor = graph.colors()[0];
  for (ColorId color : graph.colors()) {
    if (color != onlyColor) return CanonicalResult{};
  }

  std::vector<VertexId> corners;
  for (VertexId v = 0; v < n; ++v) {
    if (graph.adjacency()[v].size() == 2) corners.push_back(v);
  }
  if (corners.size() != 4) return CanonicalResult{};
  std::sort(corners.begin(), corners.end());

  VertexId root = corners[0];
  std::vector<int> rootDistance = gridBfs(graph, root);
  for (int distance : rootDistance) {
    if (distance < 0) return CanonicalResult{};
  }

  std::vector<std::pair<VertexId, int>> otherCorners;
  for (std::size_t i = 1; i < corners.size(); ++i) {
    otherCorners.push_back({corners[i], rootDistance[corners[i]]});
  }
  std::sort(otherCorners.begin(), otherCorners.end(),
            [](const auto& left, const auto& right) {
              return left.second < right.second;
            });

  VertexId xCorner = otherCorners[0].first;
  int widthMinusOne = otherCorners[0].second;
  int otherSideDistance = otherCorners[1].second;
  int oppositeDistance = otherCorners[2].second;
  if (widthMinusOne < 1 || otherSideDistance < 1) {
    return CanonicalResult{};
  }
  if (oppositeDistance != widthMinusOne + otherSideDistance) {
    return CanonicalResult{};
  }

  std::uint32_t width = static_cast<std::uint32_t>(widthMinusOne + 1);
  if (n % width != 0) return CanonicalResult{};
  std::uint32_t height = n / width;
  if (height < 2 || static_cast<int>(height - 1) != otherSideDistance) {
    return CanonicalResult{};
  }

  if (graph.edges().size() !=
      static_cast<std::size_t>((width - 1) * height +
                                width * (height - 1))) {
    return CanonicalResult{};
  }

  std::vector<int> xDistance = gridBfs(graph, xCorner);
  std::vector<std::uint32_t> rankOfVertex(n);
  std::vector<char> seenRank(n, false);
  for (VertexId v = 0; v < n; ++v) {
    int numerator = rootDistance[v] - xDistance[v] + widthMinusOne;
    if (numerator < 0 || numerator % 2 != 0) return CanonicalResult{};
    int x = numerator / 2;
    int y = rootDistance[v] - x;
    if (x < 0 || x >= static_cast<int>(width) || y < 0 ||
        y >= static_cast<int>(height)) {
      return CanonicalResult{};
    }
    std::uint32_t rank = static_cast<std::uint32_t>(y) * width +
                        static_cast<std::uint32_t>(x);
    if (rank >= n || seenRank[rank]) return CanonicalResult{};
    seenRank[rank] = true;
    rankOfVertex[v] = rank;
  }

  for (const Edge& edge : graph.edges()) {
    std::uint32_t leftRank = rankOfVertex[edge.first];
    std::uint32_t rightRank = rankOfVertex[edge.second];
    int leftX = static_cast<int>(leftRank % width);
    int leftY = static_cast<int>(leftRank / width);
    int rightX = static_cast<int>(rightRank % width);
    int rightY = static_cast<int>(rightRank / width);
    if (std::abs(leftX - rightX) + std::abs(leftY - rightY) != 1) {
      return CanonicalResult{};
    }
  }

  std::vector<VertexId> canonicalOrder(n);
  for (VertexId v = 0; v < n; ++v) {
    canonicalOrder[rankOfVertex[v]] = v;
  }

  std::uint32_t symmetryOrder = 4;
  if (width == height) symmetryOrder = 8;
  BigUint automorphismOrder(symmetryOrder);

  double elapsed =
      std::chrono::duration<double>(
          std::chrono::steady_clock::now() - started)
          .count();
  return finishCanonicalResult(graph, std::move(canonicalOrder),
                               std::move(automorphismOrder), 2, 1, elapsed);
}

}  // namespace gsb
