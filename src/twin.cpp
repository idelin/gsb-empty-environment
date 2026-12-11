#include "engine_internal.hpp"

#include <map>
#include <vector>

namespace gsb {

namespace {

using NeighborhoodKey =
    std::pair<std::uint32_t, std::vector<VertexId>>;

struct TwinBlock {
  std::vector<VertexId> vertices;
  std::uint32_t size = 1;
  std::uint32_t kind = 0;
};

std::int64_t makeBlockColor(std::uint32_t colorRank, std::uint32_t size,
                            std::uint32_t kind) {
  return static_cast<std::int64_t>(
      (static_cast<std::uint64_t>(colorRank) << 32) |
      (static_cast<std::uint64_t>(size) << 2) | kind);
}

}  // namespace

CanonicalResult solveTwinContracted(const Graph& graph,
                                    const SolveOptions& options) {
  const std::uint32_t n = graph.vertexCount();
  std::map<NeighborhoodKey, std::vector<VertexId>> openNeighborhoods;
  std::map<NeighborhoodKey, std::vector<VertexId>> closedNeighborhoods;

  for (VertexId vertex = 0; vertex < n; ++vertex) {
    const std::vector<VertexId>& openKey = graph.adjacency()[vertex];
    NeighborhoodKey openMapKey{graph.colorRanks()[vertex], openKey};
    openNeighborhoods[openMapKey].push_back(vertex);

    std::vector<VertexId> closedKey = openKey;
    auto position =
        std::lower_bound(closedKey.begin(), closedKey.end(), vertex);
    closedKey.insert(position, vertex);
    NeighborhoodKey closedMapKey{graph.colorRanks()[vertex],
                                 std::move(closedKey)};
    closedNeighborhoods[closedMapKey].push_back(vertex);
  }

  std::vector<int> blockOf(n, -1);
  std::vector<TwinBlock> blocks;

  auto addGroup = [&](const std::vector<VertexId>& vertices,
                      std::uint32_t kind) -> bool {
    if (vertices.size() < 2) return true;
    for (VertexId vertex : vertices) {
      if (blockOf[vertex] != -1) return false;
    }
    int blockId = static_cast<int>(blocks.size());
    TwinBlock block;
    block.vertices = vertices;
    block.size = static_cast<std::uint32_t>(vertices.size());
    block.kind = kind;
    for (VertexId vertex : vertices) blockOf[vertex] = blockId;
    blocks.push_back(std::move(block));
    return true;
  };

  for (const auto& entry : openNeighborhoods) {
    if (!addGroup(entry.second, 1)) return CanonicalResult{};
  }
  for (const auto& entry : closedNeighborhoods) {
    if (!addGroup(entry.second, 2)) return CanonicalResult{};
  }

  bool hasTwinBlock = false;
  for (const TwinBlock& block : blocks) {
    if (block.size >= 2) hasTwinBlock = true;
  }
  if (!hasTwinBlock) return CanonicalResult{};

  for (VertexId vertex = 0; vertex < n; ++vertex) {
    if (blockOf[vertex] != -1) continue;
    int blockId = static_cast<int>(blocks.size());
    blockOf[vertex] = blockId;
    TwinBlock block;
    block.vertices.push_back(vertex);
    block.size = 1;
    block.kind = 0;
    blocks.push_back(std::move(block));
  }

  const std::uint32_t blockCount = static_cast<std::uint32_t>(blocks.size());
  std::vector<ColorId> blockColors;
  blockColors.reserve(blockCount);
  for (const TwinBlock& block : blocks) {
    VertexId representative = block.vertices.front();
    blockColors.push_back(makeBlockColor(graph.colorRanks()[representative],
                                         block.size, block.kind));
  }

  std::vector<Edge> quotientEdges;
  quotientEdges.reserve(graph.edges().size());
  for (const Edge& edge : graph.edges()) {
    int leftBlock = blockOf[edge.first];
    int rightBlock = blockOf[edge.second];
    if (leftBlock == rightBlock) continue;
    quotientEdges.push_back({static_cast<VertexId>(leftBlock),
                             static_cast<VertexId>(rightBlock)});
  }

  Graph quotient = Graph::fromNormalized(
      blockCount, std::move(blockColors), std::move(quotientEdges));
  CanonicalResult quotientResult = solveConnected(quotient, options);
  if (!quotientResult.ok) return quotientResult;

  std::vector<VertexId> expandedOrder;
  expandedOrder.reserve(n);
  for (VertexId blockPosition = 0;
       blockPosition < quotientResult.canonicalOrder.size();
       ++blockPosition) {
    VertexId blockId = quotientResult.canonicalOrder[blockPosition];
    for (VertexId vertex : blocks[blockId].vertices) {
      expandedOrder.push_back(vertex);
    }
  }

  BigUint twinFactor(1);
  for (const TwinBlock& block : blocks) {
    if (block.size >= 2)
      twinFactor.multiplyAssign(BigUint::factorial(block.size));
  }
  BigUint automorphismOrder = std::move(twinFactor);
  automorphismOrder.multiplyAssign(quotientResult.automorphismOrder);

  return finishCanonicalResult(
      graph, std::move(expandedOrder), std::move(automorphismOrder),
      quotientResult.searchNodes, quotientResult.leafCount,
      quotientResult.elapsedSeconds);
}

}  // namespace gsb
