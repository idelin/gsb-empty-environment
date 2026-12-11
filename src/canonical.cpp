#include "engine_internal.hpp"

#include <algorithm>
#include <chrono>
#include <queue>
#include <vector>

namespace gsb {

CanonicalResult finishCanonicalResult(const Graph& graph,
                                      std::vector<VertexId> canonicalOrder,
                                      BigUint automorphismOrder,
                                      std::uint64_t searchNodes,
                                      std::uint64_t leafCount,
                                      double elapsedSeconds) {
  CanonicalResult result;
  result.ok = true;
  result.canonicalOrder = std::move(canonicalOrder);
  const std::uint32_t n = graph.vertexCount();
  result.canonicalRank.resize(n);
  result.canonicalColors.resize(n);
  for (VertexId position = 0; position < n; ++position) {
    VertexId vertex = result.canonicalOrder[position];
    result.canonicalRank[vertex] = position;
    result.canonicalColors[position] = graph.colors()[vertex];
  }
  result.canonicalEdges.reserve(graph.edges().size());
  for (const Edge& edge : graph.edges()) {
    result.canonicalEdges.push_back(packCanonicalEdge(
        result.canonicalRank[edge.first],
        result.canonicalRank[edge.second]));
  }
  std::sort(result.canonicalEdges.begin(), result.canonicalEdges.end());
  result.automorphismOrder = std::move(automorphismOrder);
  result.searchNodes = searchNodes;
  result.leafCount = leafCount;
  result.elapsedSeconds = elapsedSeconds;
  return result;
}

CanonicalResult solveConnected(const Graph& graph,
                               const SolveOptions& options) {
  const std::uint32_t n = graph.vertexCount();
  if (n == 0) {
    return finishCanonicalResult(graph, {}, BigUint(1), 0, 1, 0.0);
  }

  if (options.useTreeCanonicalization &&
      graph.edges().size() == static_cast<std::size_t>(n - 1)) {
    return solveTree(graph);
  }

  if (options.useCycleCanonicalization) {
    CanonicalResult cycle = solveCycle(graph);
    if (cycle.ok) return cycle;
  }

  if (options.useHypercubeCanonicalization) {
    CanonicalResult hypercube = solveHypercube(graph);
    if (hypercube.ok) return hypercube;
  }

  if (options.useGridCanonicalization) {
    CanonicalResult grid = solveGrid(graph);
    if (grid.ok) return grid;
  }

  if (options.useTwinContraction) {
    CanonicalResult contracted = solveTwinContracted(graph, options);
    if (contracted.ok) return contracted;
  }

  return solveGeneral(graph, options);
}

namespace {

struct ComponentSolution {
  std::vector<VertexId> vertices;
  CanonicalResult result;
  std::vector<VertexId> globalOrder;
  VertexId minimumVertex = UINT32_MAX;
};

bool componentCodeLess(const ComponentSolution& left,
                       const ComponentSolution& right) {
  const CanonicalResult& a = left.result;
  const CanonicalResult& b = right.result;
  if (a.canonicalColors != b.canonicalColors) {
    return a.canonicalColors < b.canonicalColors;
  }
  if (a.canonicalEdges != b.canonicalEdges) {
    return a.canonicalEdges < b.canonicalEdges;
  }
  return left.minimumVertex < right.minimumVertex;
}

bool componentCodeEqual(const CanonicalResult& left,
                        const CanonicalResult& right) {
  return sameCanonicalForm(left, right);
}

}  // namespace

CanonicalResult canonicalize(const Graph& graph,
                             const SolveOptions& options) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint32_t n = graph.vertexCount();
  if (n == 0) {
    CanonicalResult result =
        finishCanonicalResult(graph, {}, BigUint(1), 0, 1, 0.0);
    result.elapsedSeconds =
        std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started)
            .count();
    return result;
  }

  std::vector<int> componentId(n, -1);
  std::vector<std::vector<VertexId>> components;
  for (VertexId seed = 0; seed < n; ++seed) {
    if (componentId[seed] != -1) continue;
    const int id = static_cast<int>(components.size());
    std::vector<VertexId> component;
    std::queue<VertexId> queue;
    queue.push(seed);
    componentId[seed] = id;
    while (!queue.empty()) {
      VertexId vertex = queue.front();
      queue.pop();
      component.push_back(vertex);
      for (VertexId neighbor : graph.adjacency()[vertex]) {
        if (componentId[neighbor] == -1) {
          componentId[neighbor] = id;
          queue.push(neighbor);
        }
      }
    }
    components.push_back(std::move(component));
  }

  std::vector<ComponentSolution> solutions;
  solutions.reserve(components.size());
  std::uint64_t totalNodes = 0;
  std::uint64_t totalLeaves = 0;
  std::vector<VertexId> localId(n, UINT32_MAX);

  for (const std::vector<VertexId>& component : components) {
    const std::uint32_t componentSize =
        static_cast<std::uint32_t>(component.size());
    std::vector<ColorId> localColors;
    localColors.reserve(componentSize);
    VertexId minimumVertex = UINT32_MAX;
    for (VertexId i = 0; i < componentSize; ++i) {
      VertexId vertex = component[i];
      localId[vertex] = i;
      localColors.push_back(graph.colors()[vertex]);
      minimumVertex = std::min(minimumVertex, vertex);
    }

    std::vector<Edge> localEdges;
    localEdges.reserve(component.size());
    for (const Edge& edge : graph.edges()) {
      if (componentId[edge.first] != componentId[edge.second] ||
          componentId[edge.first] < 0) {
        continue;
      }
      if (localId[edge.first] == UINT32_MAX) continue;
      localEdges.push_back({localId[edge.first], localId[edge.second]});
    }
    for (VertexId vertex : component) localId[vertex] = UINT32_MAX;

    Graph componentGraph = Graph::fromNormalized(
        componentSize, std::move(localColors), std::move(localEdges));
    CanonicalResult componentResult =
        solveConnected(componentGraph, options);
    if (!componentResult.ok) {
      CanonicalResult failure;
      failure.error = componentResult.error;
      return failure;
    }

    std::vector<VertexId> globalOrder;
    globalOrder.reserve(componentSize);
    for (VertexId localVertex : componentResult.canonicalOrder) {
      globalOrder.push_back(component[localVertex]);
    }
    totalNodes += componentResult.searchNodes;
    totalLeaves += componentResult.leafCount;
    solutions.push_back({component, std::move(componentResult),
                         std::move(globalOrder), minimumVertex});
  }

  std::sort(solutions.begin(), solutions.end(), componentCodeLess);

  std::vector<VertexId> canonicalOrder;
  canonicalOrder.reserve(n);
  BigUint automorphismOrder(1);
  for (const ComponentSolution& solution : solutions) {
    canonicalOrder.insert(canonicalOrder.end(),
                          solution.globalOrder.begin(),
                          solution.globalOrder.end());
    automorphismOrder.multiplyAssign(solution.result.automorphismOrder);
  }

  for (std::size_t i = 0; i < solutions.size();) {
    std::size_t j = i + 1;
    while (j < solutions.size() &&
           componentCodeEqual(solutions[i].result, solutions[j].result)) {
      ++j;
    }
    std::uint32_t multiplicity = static_cast<std::uint32_t>(j - i);
    automorphismOrder.multiplyAssign(BigUint::factorial(multiplicity));
    i = j;
  }

  const auto finished = std::chrono::steady_clock::now();
  double elapsed =
      std::chrono::duration<double>(finished - started).count();
  CanonicalResult result = finishCanonicalResult(
      graph, std::move(canonicalOrder), std::move(automorphismOrder),
      totalNodes, totalLeaves, elapsed);
  result.elapsedSeconds = elapsed;
  return result;
}

}  // namespace gsb
