#include "cgv2/oom.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cgv2 {
namespace {

struct LocatedProcess {
  const ProcessInfo* info = nullptr;
  const Node* cgroup = nullptr;
};

void collectProcesses(const Node& node,
                      std::vector<LocatedProcess>& output) {
  for (const auto& entry : node.processes()) {
    LocatedProcess located;
    located.info = &entry.second;
    located.cgroup = &node;
    output.push_back(located);
  }
  for (const std::unique_ptr<Node>& child : node.children()) {
    collectProcesses(*child, output);
  }
}

const Node* nearestOomGroup(const Node& node) noexcept {
  const Node* current = &node;
  while (current != nullptr) {
    if (current->oomGroup()) {
      return current;
    }
    current = current->parent();
  }
  return nullptr;
}

struct KillUnit {
  const Node* group = nullptr;  // null for an individual process
  std::vector<LocatedProcess> members;
  int maxScore = std::numeric_limits<int>::min();
  Bytes totalBytes = 0U;
  std::string path;
};

void updateUnitStats(KillUnit& unit) {
  for (const LocatedProcess& member : unit.members) {
    unit.maxScore = std::max(unit.maxScore, member.info->oomScoreAdj);
    if (unit.totalBytes > kU64Max - member.info->memoryBytes) {
      unit.totalBytes = kU64Max;
    } else {
      unit.totalBytes += member.info->memoryBytes;
    }
  }
}

bool unitBetter(const KillUnit& candidate, const KillUnit& incumbent) {
  if (candidate.maxScore != incumbent.maxScore) {
    return candidate.maxScore > incumbent.maxScore;
  }
  if (candidate.totalBytes != incumbent.totalBytes) {
    return candidate.totalBytes > incumbent.totalBytes;
  }
  if (candidate.path != incumbent.path) {
    return candidate.path < incumbent.path;
  }
  const Pid candidatePid = candidate.members.front().info->pid;
  const Pid incumbentPid = incumbent.members.front().info->pid;
  return candidatePid < incumbentPid;
}

bool victimOrder(const OomVictim& lhs, const OomVictim& rhs) {
  if (lhs.oomScoreAdj != rhs.oomScoreAdj) {
    return lhs.oomScoreAdj > rhs.oomScoreAdj;
  }
  if (lhs.memoryBytes != rhs.memoryBytes) {
    return lhs.memoryBytes > rhs.memoryBytes;
  }
  return lhs.pid < rhs.pid;
}

}  // namespace

OomPlan selectOomVictims(const Node& scope) {
  std::vector<LocatedProcess> processes;
  collectProcesses(scope, processes);
  if (processes.empty()) {
    return OomPlan{};
  }

  std::map<const Node*, KillUnit> groups;
  std::vector<KillUnit> individuals;
  for (const LocatedProcess& located : processes) {
    const Node* group = nearestOomGroup(*located.cgroup);
    if (group != nullptr) {
      KillUnit& unit = groups[group];
      unit.group = group;
      unit.members.push_back(located);
    } else {
      KillUnit unit;
      unit.members.push_back(located);
      individuals.push_back(std::move(unit));
    }
  }

  std::vector<KillUnit> units;
  units.reserve(groups.size() + individuals.size());
  for (auto& entry : groups) {
    KillUnit& unit = entry.second;
    updateUnitStats(unit);
    unit.path = makeNodePath(*unit.group);
    units.push_back(std::move(unit));
  }
  for (KillUnit& unit : individuals) {
    updateUnitStats(unit);
    unit.path = makeNodePath(*unit.members.front().cgroup);
    units.push_back(std::move(unit));
  }

  const KillUnit* best = &units.front();
  for (const KillUnit& unit : units) {
    if (unitBetter(unit, *best)) {
      best = &unit;
    }
  }

  OomPlan plan;
  if (best->group != nullptr) {
    plan.wholeGroup = true;
    plan.group = best->group;
    // A group kill covers the entire subtree, including processes outside the
    // scope from which the group was reached.
    std::vector<LocatedProcess> groupProcesses;
    collectProcesses(*best->group, groupProcesses);
    for (const LocatedProcess& located : groupProcesses) {
      OomVictim victim;
      victim.pid = located.info->pid;
      victim.oomScoreAdj = located.info->oomScoreAdj;
      victim.memoryBytes = located.info->memoryBytes;
      victim.cgroup = located.cgroup;
      plan.victims.push_back(victim);
    }
  } else {
    const LocatedProcess& located = best->members.front();
    OomVictim victim;
    victim.pid = located.info->pid;
    victim.oomScoreAdj = located.info->oomScoreAdj;
    victim.memoryBytes = located.info->memoryBytes;
    victim.cgroup = located.cgroup;
    plan.victims.push_back(victim);
  }

  std::sort(plan.victims.begin(), plan.victims.end(), victimOrder);
  return plan;
}

}  // namespace cgv2
