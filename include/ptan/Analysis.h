#ifndef PTAN_ANALYSIS_H
#define PTAN_ANALYSIS_H

#include "ptan/Program.h"
#include "ptan/SparseBitVector.h"

#include <cstdint>
#include <queue>
#include <set>
#include <string>
#include <vector>

namespace ptan {

enum class AliasResult : uint8_t {
  NoAlias,   // points-to sets are disjoint
  MayAlias,  // sets intersect but no single common target is forced
  MustAlias  // both sets are the same singleton target
};

const char *toString(AliasResult result);

struct AnalysisStats {
  uint64_t worklistSteps = 0;
  uint64_t edgeAttempts = 0;
  uint64_t uniqueEdges = 0;
  uint64_t seedBits = 0;

  uint64_t offlineSccGroups = 0;
  uint64_t offlineNodesCollapsed = 0;

  uint64_t cycleChecks = 0;
  uint64_t onlineCyclesFound = 0;
  uint64_t onlineSccGroups = 0;
  uint64_t onlineNodesCollapsed = 0;

  uint64_t gepResolutions = 0;
  uint64_t callResolutions = 0;   // distinct (call site, resolved function)
  uint64_t callWiringEdges = 0;   // unique parameter/return edges added
};

struct ClosureReport {
  bool ok = true;
  std::vector<std::string> violations;
};

// Andersen-style flow-insensitive inclusion points-to analysis with
// field-sensitive objects, sparse bitvectors, a worklist constraint
// graph with dynamic edges, indirect-call wiring and both offline
// (initial Copy graph SCC) and online (cycle-closing edge SCC sweep)
// cycle elimination backed by a union-find collapse.
class Analysis {
public:
  explicit Analysis(Program &program);

  // Runs the fixed-point solve once on the built program. Construct a
  // fresh Analysis to solve the same Program again.
  void run();

  // Points-to set of the canonical representative of `node`. The set
  // contains exact original target node ids (field slots included),
  // so it can be compared 1:1 against a non-collapsed oracle.
  const SparseBitVector &pointsTo(NodeId node) const;
  std::vector<NodeId> pointsToList(NodeId node) const;

  AliasResult alias(NodeId a, NodeId b) const;
  bool noAlias(NodeId a, NodeId b) const;
  bool mayAlias(NodeId a, NodeId b) const;
  bool mustAlias(NodeId a, NodeId b) const;

  // True when both nodes were collapsed into one points-to-equivalent
  // representative by cycle elimination.
  bool pointsToEquivalent(NodeId a, NodeId b) const;

  // Re-checks every constraint against the final sets (the transitive
  // closure condition). Returns all violated inclusions; an empty
  // violation list means the result is a closed fixed point.
  ClosureReport verifyClosure() const;

  const AnalysisStats &stats() const { return stats_; }

  uint32_t nodeCount() const { return nodeCount_; }

private:
  struct TriggerLists {
    std::vector<std::size_t> loads;
    std::vector<std::size_t> stores;
    std::vector<std::size_t> geps;
    std::vector<std::size_t> calls;
  };

  void buildTriggers();

  NodeId findRoot(NodeId x);
  NodeId findRootConst(NodeId x) const;
  void ensureCapacity(uint32_t required);
  void enqueue(NodeId root);

  bool addEdge(NodeId src, NodeId dst);
  bool createsCycle(NodeId from, NodeId to) const;
  bool runOnlineSccSweep();
  void runOfflineCycleElimination();
  void collapseGroup(const std::vector<NodeId> &members);
  NodeId unite(NodeId a, NodeId b);

  void drainWorklist();
  void processNode(NodeId node);
  void processLoad(const LoadConstraint &constraint);
  void processStore(const StoreConstraint &constraint);
  void processGep(const GepConstraint &constraint);
  void processCall(const CallConstraint &constraint);

  NodeId resolveGepTarget(NodeId base, uint32_t fieldIndex, bool arrayFold);

  Program &program_;
  uint32_t nodeCount_;

  std::vector<SparseBitVector> pointsTo_;
  std::vector<uint32_t> parent_;
  std::vector<uint32_t> dsuSize_;
  std::vector<std::set<NodeId>> outgoing_;
  std::vector<TriggerLists> triggers_;

  std::queue<NodeId> worklist_;
  std::vector<char> queued_;

  AnalysisStats stats_;
};

} // namespace ptan

#endif // PTAN_ANALYSIS_H
