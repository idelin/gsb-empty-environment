#include "engine_internal.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <queue>
#include <vector>

namespace gsb {

namespace {

struct RootedHalf {
  VertexId root = 0;
  VertexId blocked = UINT32_MAX;
  std::vector<int> parent;
  std::vector<VertexId> preorder;
};

RootedHalf buildRootedHalf(const Graph& graph, VertexId root,
                           VertexId blocked) {
  const std::uint32_t n = graph.vertexCount();
  RootedHalf half;
  half.root = root;
  half.blocked = blocked;
  half.parent.assign(n, -2);
  half.parent[root] = -1;
  std::vector<VertexId> stack;
  stack.push_back(root);
  while (!stack.empty()) {
    VertexId vertex = stack.back();
    stack.pop_back();
    half.preorder.push_back(vertex);
    for (VertexId neighbor : graph.adjacency()[vertex]) {
      if (neighbor == blocked || half.parent[neighbor] != -2) continue;
      half.parent[neighbor] = static_cast<int>(vertex);
      stack.push_back(neighbor);
    }
  }
  return half;
}

}  // namespace

CanonicalResult solveTree(const Graph& graph) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint32_t n = graph.vertexCount();

  std::vector<std::uint32_t> degree(n);
  std::vector<char> removed(n, false);
  std::queue<VertexId> leaves;
  for (VertexId v = 0; v < n; ++v) {
    degree[v] = static_cast<std::uint32_t>(graph.adjacency()[v].size());
    if (degree[v] <= 1) leaves.push(v);
  }

  std::uint32_t remaining = n;
  while (remaining > 2 && !leaves.empty()) {
    const std::size_t layerSize = leaves.size();
    remaining -= static_cast<std::uint32_t>(layerSize);
    for (std::size_t i = 0; i < layerSize; ++i) {
      VertexId vertex = leaves.front();
      leaves.pop();
      if (removed[vertex]) continue;
      removed[vertex] = true;
      for (VertexId neighbor : graph.adjacency()[vertex]) {
        if (removed[neighbor]) continue;
        --degree[neighbor];
        if (degree[neighbor] == 1) leaves.push(neighbor);
      }
    }
  }

  std::vector<VertexId> centers;
  for (VertexId v = 0; v < n; ++v) {
    if (!removed[v]) centers.push_back(v);
  }
  std::sort(centers.begin(), centers.end());

  RootedHalf first = buildRootedHalf(graph, centers.front(),
                                     centers.size() == 2 ? centers[1]
                                                         : UINT32_MAX);
  RootedHalf second;
  bool hasSecond = centers.size() == 2;
  if (hasSecond) {
    second = buildRootedHalf(graph, centers[1], centers[0]);
  }

  struct TreeType {
    std::uint32_t colorRank;
    std::vector<int> childTypes;
  };

  std::vector<TreeType> types;
  std::map<std::pair<std::uint32_t, std::vector<int>>, int> interned;
  std::vector<int> nodeType(n, -1);

  auto classifyHalf = [&](const RootedHalf& half) {
    for (auto it = half.preorder.rbegin(); it != half.preorder.rend(); ++it) {
      VertexId vertex = *it;
      std::vector<int> childTypes;
      for (VertexId neighbor : graph.adjacency()[vertex]) {
        if (half.parent[neighbor] == static_cast<int>(vertex)) {
          childTypes.push_back(nodeType[neighbor]);
        }
      }
      std::sort(childTypes.begin(), childTypes.end());
      std::pair<std::uint32_t, std::vector<int>> key{
          graph.colorRanks()[vertex], std::move(childTypes)};
      auto found = interned.find(key);
      if (found == interned.end()) {
        int id = static_cast<int>(types.size());
        interned.emplace(key, id);
        types.push_back({key.first, key.second});
        nodeType[vertex] = id;
      } else {
        nodeType[vertex] = found->second;
      }
    }
  };

  classifyHalf(first);
  if (hasSecond) classifyHalf(second);

  const int typeCount = static_cast<int>(types.size());
  std::vector<int> height(typeCount, 0);
  for (int id = 0; id < typeCount; ++id) {
    for (int child : types[id].childTypes) {
      height[id] = std::max(height[id], height[child] + 1);
    }
  }

  std::vector<std::vector<int>> orderedChildren(typeCount);
  auto compareTypes = [&](auto&& self, int leftType, int rightType) -> int {
    if (types[leftType].colorRank != types[rightType].colorRank) {
      return types[leftType].colorRank < types[rightType].colorRank ? -1 : 1;
    }
    const auto& leftChildren = orderedChildren[leftType];
    const auto& rightChildren = orderedChildren[rightType];
    const std::size_t common = std::min(leftChildren.size(),
                                        rightChildren.size());
    for (std::size_t i = 0; i < common; ++i) {
      int comparison = self(self, leftChildren[i], rightChildren[i]);
      if (comparison != 0) return comparison;
    }
    if (leftChildren.size() != rightChildren.size()) {
      return leftChildren.size() < rightChildren.size() ? -1 : 1;
    }
    return 0;
  };

  for (int currentHeight = 0; currentHeight <= static_cast<int>(n);
       ++currentHeight) {
    for (int id = 0; id < typeCount; ++id) {
      if (height[id] != currentHeight) continue;
      orderedChildren[id] = types[id].childTypes;
      std::sort(orderedChildren[id].begin(), orderedChildren[id].end(),
                [&](int leftType, int rightType) {
                  return compareTypes(compareTypes, leftType, rightType) < 0;
                });
    }
  }

  std::vector<int> typeOrder(typeCount);
  for (int id = 0; id < typeCount; ++id) typeOrder[id] = id;
  std::sort(typeOrder.begin(), typeOrder.end(), [&](int leftType,
                                                    int rightType) {
    return compareTypes(compareTypes, leftType, rightType) < 0;
  });
  std::vector<int> canonicalTypeRank(typeCount);
  for (int rank = 0; rank < typeCount; ++rank) {
    canonicalTypeRank[typeOrder[rank]] = rank;
  }

  std::vector<BigUint> typeAutomorphism(typeCount, BigUint(1));
  for (int id = 0; id < typeCount; ++id) {
    BigUint count(1);
    const auto& children = types[id].childTypes;
    for (std::size_t i = 0; i < children.size();) {
      std::size_t j = i + 1;
      while (j < children.size() && children[j] == children[i]) ++j;
      std::uint32_t multiplicity = static_cast<std::uint32_t>(j - i);
      count.multiplyAssign(BigUint::factorial(multiplicity));
      count.multiplyAssign(
          BigUint::power(typeAutomorphism[children[i]], multiplicity));
      i = j;
    }
    typeAutomorphism[id] = std::move(count);
  }

  const RootedHalf* firstHalf = &first;
  const RootedHalf* secondHalf = &second;
  if (hasSecond &&
      canonicalTypeRank[nodeType[centers[1]]] <
          canonicalTypeRank[nodeType[centers[0]]]) {
    firstHalf = &second;
    secondHalf = &first;
  }

  std::vector<VertexId> canonicalOrder;
  canonicalOrder.reserve(n);
  for (const RootedHalf* half : {firstHalf, secondHalf}) {
    if (half == nullptr || half->preorder.empty()) continue;
    std::vector<VertexId> stack;
    stack.push_back(half->root);
    while (!stack.empty()) {
      VertexId vertex = stack.back();
      stack.pop_back();
      canonicalOrder.push_back(vertex);
      std::vector<VertexId> children;
      for (VertexId neighbor : graph.adjacency()[vertex]) {
        if (half->parent[neighbor] == static_cast<int>(vertex)) {
          children.push_back(neighbor);
        }
      }
      std::sort(children.begin(), children.end(), [&](VertexId left,
                                                       VertexId right) {
        int leftRank = canonicalTypeRank[nodeType[left]];
        int rightRank = canonicalTypeRank[nodeType[right]];
        if (leftRank != rightRank) return leftRank < rightRank;
        return left < right;
      });
      for (auto it = children.rbegin(); it != children.rend(); ++it) {
        stack.push_back(*it);
      }
    }
  }

  BigUint automorphismOrder(1);
  automorphismOrder.multiplyAssign(typeAutomorphism[nodeType[centers[0]]]);
  if (hasSecond) {
    automorphismOrder.multiplyAssign(
        typeAutomorphism[nodeType[centers[1]]]);
    if (nodeType[centers[0]] == nodeType[centers[1]]) {
      automorphismOrder.multiply(2);
    }
  }

  const auto finished = std::chrono::steady_clock::now();
  double seconds =
      std::chrono::duration<double>(finished - started).count();
  return finishCanonicalResult(graph, std::move(canonicalOrder),
                               std::move(automorphismOrder), n, 1, seconds);
}

}  // namespace gsb
