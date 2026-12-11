#pragma once

#include "gsb/graph.hpp"

#include <cstdint>
#include <vector>

namespace gsb {

class RefinedPartition {
public:
  std::uint32_t vertexCount = 0;
  std::vector<VertexId> order;
  std::vector<std::uint32_t> position;
  std::vector<std::uint32_t> classOf;
  std::vector<std::uint32_t> classStart;
  std::vector<std::uint32_t> classSize;

  static RefinedPartition initialColors(const Graph& graph);

  static RefinedPartition initialClasses(
      const Graph& graph,
      const std::vector<std::uint32_t>& initialClass);

  std::uint32_t classCount() const;
  void rebuildMetadata();
  bool refineOnce(const Graph& graph);
  void refineStable(const Graph& graph);
  RefinedPartition individualize(VertexId vertex) const;
  std::uint32_t selectTargetCell() const;
};

std::vector<std::uint64_t> computeStructuralKeys(const Graph& graph);

std::vector<std::uint32_t> compressClassKeys(
    const std::vector<std::uint64_t>& keys);

std::vector<std::uint32_t> structuralBaseClasses(const Graph& graph);

}  // namespace gsb
