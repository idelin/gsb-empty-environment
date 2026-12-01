#pragma once

#include "cgv2/cgroup_tree.hpp"
#include "cgv2/types.hpp"

#include <vector>

namespace cgv2 {

struct ReclaimSlice {
  Node* node = nullptr;
  Bytes bytes = 0U;
  Pages pages = 0U;
};

struct ReclaimPlan {
  Bytes targetBytes = 0U;
  Pages targetPages = 0U;
  Bytes allocatedBytes = 0U;
  Pages allocatedPages = 0U;
  std::vector<ReclaimSlice> slices;

  bool empty() const noexcept { return slices.empty(); }
};

// Distributes a reclaim target across the reclaimable leaves of scope.
// The first pass never crosses effective memory.low; a second pass may use
// the space between effective memory.low and effective memory.min.  Neither
// pass ever crosses effective memory.min.
ReclaimPlan buildReclaimPlan(Node* scope, Bytes targetBytes, Bytes pageSize);

}  // namespace cgv2
