#include "partition.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace gsb {

RefinedPartition RefinedPartition::initialColors(const Graph& graph) {
  RefinedPartition partition;
  partition.vertexCount = graph.vertexCount();
  partition.order.resize(partition.vertexCount);
  for (VertexId v = 0; v < partition.vertexCount; ++v) {
    partition.order[v] = v;
  }
  std::sort(partition.order.begin(), partition.order.end(),
            [&](VertexId left, VertexId right) {
              std::uint32_t leftColor = graph.colorRanks()[left];
              std::uint32_t rightColor = graph.colorRanks()[right];
              if (leftColor != rightColor) return leftColor < rightColor;
              return left < right;
            });
  partition.rebuildMetadata();
  return partition;
}

RefinedPartition RefinedPartition::initialClasses(
    const Graph& graph,
    const std::vector<std::uint32_t>& initialClass) {
  RefinedPartition partition;
  partition.vertexCount = graph.vertexCount();
  partition.order.resize(partition.vertexCount);
  for (VertexId v = 0; v < partition.vertexCount; ++v) {
    partition.order[v] = v;
  }
  std::sort(partition.order.begin(), partition.order.end(),
            [&](VertexId left, VertexId right) {
              if (initialClass[left] != initialClass[right]) {
                return initialClass[left] < initialClass[right];
              }
              return left < right;
            });
  partition.classOf = initialClass;
  partition.rebuildMetadata();
  return partition;
}

std::uint32_t RefinedPartition::classCount() const {
  return static_cast<std::uint32_t>(classStart.size());
}

void RefinedPartition::rebuildMetadata() {
  position.resize(vertexCount);
  classOf.resize(vertexCount);
  classStart.clear();
  classSize.clear();
  std::uint32_t currentClass = 0;
  std::uint32_t previousOriginalClass = UINT32_MAX;
  for (std::uint32_t i = 0; i < vertexCount; ++i) {
    VertexId vertex = order[i];
    position[vertex] = i;
    std::uint32_t originalClass = classOf[vertex];
    if (i == 0 || originalClass != previousOriginalClass) {
      classStart.push_back(i);
      classSize.push_back(1);
      currentClass = static_cast<std::uint32_t>(classStart.size() - 1);
    } else {
      ++classSize.back();
    }
    classOf[vertex] = currentClass;
    previousOriginalClass = originalClass;
  }
}

bool RefinedPartition::refineOnce(const Graph& graph) {
  const std::uint32_t countClasses = classCount();
  std::vector<std::uint32_t> neighborCount(countClasses, 0);
  std::vector<std::uint32_t> touched;
  touched.reserve(countClasses);
  std::vector<std::vector<std::uint32_t>> signatures(vertexCount);

  for (VertexId vertex = 0; vertex < vertexCount; ++vertex) {
    std::vector<std::uint32_t>& signature = signatures[vertex];
    signature.clear();
    signature.push_back(classOf[vertex]);
    touched.clear();
    for (VertexId neighbor : graph.adjacency()[vertex]) {
      std::uint32_t neighborClass = classOf[neighbor];
      if (neighborCount[neighborClass] == 0) touched.push_back(neighborClass);
      ++neighborCount[neighborClass];
    }
    std::sort(touched.begin(), touched.end());
    for (std::uint32_t neighborClass : touched) {
      signature.push_back(neighborClass);
      signature.push_back(neighborCount[neighborClass]);
      neighborCount[neighborClass] = 0;
    }
  }

  std::sort(order.begin(), order.end(), [&](VertexId left, VertexId right) {
    const auto& leftSignature = signatures[left];
    const auto& rightSignature = signatures[right];
    if (leftSignature != rightSignature) {
      return std::lexicographical_compare(
          leftSignature.begin(), leftSignature.end(),
          rightSignature.begin(), rightSignature.end());
    }
    return left < right;
  });

  std::vector<std::uint32_t> newClassOf(vertexCount);
  std::vector<std::uint32_t> newStart;
  std::vector<std::uint32_t> newSize;
  std::uint32_t newClass = 0;
  for (std::uint32_t i = 0; i < vertexCount; ++i) {
    VertexId vertex = order[i];
    if (i == 0 || signatures[order[i - 1]] != signatures[vertex]) {
      newStart.push_back(i);
      newSize.push_back(0);
      newClass = static_cast<std::uint32_t>(newStart.size() - 1);
    }
    newClassOf[vertex] = newClass;
    ++newSize[newClass];
    position[vertex] = i;
  }
  classOf = std::move(newClassOf);
  classStart = std::move(newStart);
  classSize = std::move(newSize);
  return classCount() != countClasses;
}

void RefinedPartition::refineStable(const Graph& graph) {
  while (refineOnce(graph)) {
  }
}

RefinedPartition RefinedPartition::individualize(VertexId vertex) const {
  RefinedPartition child = *this;
  std::uint32_t newClass = child.classCount();
  child.classOf[vertex] = newClass;
  child.order.clear();
  child.order.reserve(vertexCount);
  for (VertexId v = 0; v < vertexCount; ++v) child.order.push_back(v);
  std::sort(child.order.begin(), child.order.end(),
            [&](VertexId left, VertexId right) {
              if (child.classOf[left] != child.classOf[right]) {
                return child.classOf[left] < child.classOf[right];
              }
              return left < right;
            });
  child.rebuildMetadata();
  return child;
}

std::uint32_t RefinedPartition::selectTargetCell() const {
  std::uint32_t selected = UINT32_MAX;
  std::uint32_t bestSize = UINT32_MAX;
  for (std::uint32_t c = 0; c < classCount(); ++c) {
    if (classSize[c] <= 1) continue;
    if (classSize[c] < bestSize) {
      bestSize = classSize[c];
      selected = c;
    }
  }
  return selected;
}

std::vector<std::uint64_t> computeStructuralKeys(const Graph& graph) {
  const std::uint32_t n = graph.vertexCount();
  std::vector<std::vector<VertexId>> outgoing(n);
  for (const Edge& edge : graph.edges()) {
    std::size_t leftDegree = graph.adjacency()[edge.first].size();
    std::size_t rightDegree = graph.adjacency()[edge.second].size();
    bool leftFirst = leftDegree < rightDegree ||
                     (leftDegree == rightDegree &&
                      edge.first < edge.second);
    if (leftFirst) outgoing[edge.first].push_back(edge.second);
    else outgoing[edge.second].push_back(edge.first);
  }

  std::vector<std::uint64_t> triangles(n, 0);
  std::vector<std::uint32_t> mark(n, 0);
  std::uint32_t stamp = 0;
  for (VertexId u = 0; u < n; ++u) {
    ++stamp;
    for (VertexId v : outgoing[u]) mark[v] = stamp;
    for (VertexId v : outgoing[u]) {
      for (VertexId w : outgoing[v]) {
        if (mark[w] == stamp) {
          ++triangles[u];
          ++triangles[v];
          ++triangles[w];
        }
      }
    }
  }

  std::vector<std::uint64_t> keys(n);
  for (VertexId v = 0; v < n; ++v) {
    keys[v] = (static_cast<std::uint64_t>(graph.colorRanks()[v]) << 48) |
              (static_cast<std::uint64_t>(graph.adjacency()[v].size()) << 32) |
              (triangles[v] & 0xffffffffULL);
  }
  return keys;
}

std::vector<std::uint32_t> compressClassKeys(
    const std::vector<std::uint64_t>& keys) {
  std::vector<std::uint64_t> uniqueKeys = keys;
  std::sort(uniqueKeys.begin(), uniqueKeys.end());
  uniqueKeys.erase(std::unique(uniqueKeys.begin(), uniqueKeys.end()),
                   uniqueKeys.end());
  std::vector<std::uint32_t> classes(keys.size());
  for (std::size_t i = 0; i < keys.size(); ++i) {
    classes[i] = static_cast<std::uint32_t>(
        std::lower_bound(uniqueKeys.begin(), uniqueKeys.end(), keys[i]) -
        uniqueKeys.begin());
  }
  return classes;
}

std::vector<std::uint32_t> structuralBaseClasses(const Graph& graph) {
  return compressClassKeys(computeStructuralKeys(graph));
}

}  // namespace gsb
