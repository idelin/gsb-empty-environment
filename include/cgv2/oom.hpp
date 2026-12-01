#pragma once

#include "cgv2/cgroup_tree.hpp"

#include <vector>

namespace cgv2 {

struct OomVictim {
  Pid pid = 0;
  int oomScoreAdj = 0;
  Bytes memoryBytes = 0;
  const Node* cgroup = nullptr;
};

struct OomPlan {
  // When memory.oom.group is set on the selected cgroup, the whole subtree is
  // terminated as one atomic unit and wholeGroup is true.
  bool wholeGroup = false;
  const Node* group = nullptr;
  std::vector<OomVictim> victims;

  bool empty() const noexcept { return victims.empty(); }
};

// Selects an OOM victim (or an entire oom.group subtree) below scope.
//
// Selection priority is: highest oom_score_adj, then largest charged memory,
// then lexicographic cgroup path and pid.  Processes inherit the nearest
// ancestor marked with memory.oom.group, so selecting such a unit returns all
// processes in that cgroup and its descendants.
OomPlan selectOomVictims(const Node& scope);

}  // namespace cgv2
