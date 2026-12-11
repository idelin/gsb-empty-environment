#include "engine_internal.hpp"
#include "partition.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace gsb {

namespace {

struct CountFrame {
  std::size_t depth = 0;
  std::uint32_t nextCandidate = 0;
};

}  // namespace

BigUint countGeneralAutomorphisms(const Graph& graph,
                                  const SolveOptions& options) {
  (void)options;
  const std::uint32_t n = graph.vertexCount();
  if (n == 0) return BigUint(1);

  RefinedPartition partition =
      RefinedPartition::initialClasses(graph, structuralBaseClasses(graph));
  partition.refineStable(graph);

  std::vector<int> mapping(n, -1);
  std::vector<int> reverseMapping(n, -1);
  std::vector<VertexId> variables;
  variables.reserve(n);

  for (std::uint32_t c = 0; c < partition.classCount(); ++c) {
    std::uint32_t begin = partition.classStart[c];
    if (partition.classSize[c] == 1) {
      VertexId fixed = partition.order[begin];
      mapping[fixed] = static_cast<int>(fixed);
      reverseMapping[fixed] = static_cast<int>(fixed);
    } else {
      for (std::uint32_t i = 0; i < partition.classSize[c]; ++i) {
        variables.push_back(partition.order[begin + i]);
      }
    }
  }

  if (variables.empty()) return BigUint(1);

  std::sort(variables.begin(), variables.end(), [&](VertexId left,
                                                    VertexId right) {
    std::uint32_t leftClass = partition.classOf[left];
    std::uint32_t rightClass = partition.classOf[right];
    if (partition.classSize[leftClass] != partition.classSize[rightClass]) {
      return partition.classSize[leftClass] <
             partition.classSize[rightClass];
    }
    std::size_t leftDegree = graph.adjacency()[left].size();
    std::size_t rightDegree = graph.adjacency()[right].size();
    if (leftDegree != rightDegree) return leftDegree > rightDegree;
    return left < right;
  });

  const std::size_t variableCount = variables.size();
  std::vector<CountFrame> stack;
  stack.reserve(variableCount);
  stack.push_back({0, 0});
  BigUint count(0);

  auto undoAssignment = [&](VertexId source) {
    int target = mapping[source];
    if (target != -1) {
      reverseMapping[static_cast<VertexId>(target)] = -1;
      mapping[source] = -1;
    }
  };

  while (!stack.empty()) {
    CountFrame& frame = stack.back();
    VertexId source = variables[frame.depth];
    std::uint32_t classId = partition.classOf[source];
    std::uint32_t classSize = partition.classSize[classId];
    std::uint32_t begin = partition.classStart[classId];

    if (frame.nextCandidate >= classSize) {
      undoAssignment(source);
      stack.pop_back();
      continue;
    }

    VertexId target = partition.order[begin + frame.nextCandidate++];
    if (reverseMapping[target] != -1 ||
        graph.colors()[source] != graph.colors()[target]) {
      continue;
    }

    bool compatible = true;
    for (std::size_t prior = 0; prior < frame.depth; ++prior) {
      VertexId priorSource = variables[prior];
      VertexId priorTarget =
          static_cast<VertexId>(mapping[priorSource]);
      if (graph.hasEdge(source, priorSource) !=
          graph.hasEdge(target, priorTarget)) {
        compatible = false;
        break;
      }
    }
    if (!compatible) continue;

    if (mapping[source] != -1) undoAssignment(source);
    mapping[source] = static_cast<int>(target);
    reverseMapping[target] = static_cast<int>(source);

    if (frame.depth + 1 == variableCount) {
      count += BigUint(1);
      undoAssignment(source);
    } else {
      stack.push_back({frame.depth + 1, 0});
    }
  }

  return count;
}

}  // namespace gsb
