#include "ptan/Analysis.h"

#include <algorithm>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace ptan {

const char *toString(AliasResult result) {
  switch (result) {
  case AliasResult::NoAlias:
    return "NoAlias";
  case AliasResult::MayAlias:
    return "MayAlias";
  case AliasResult::MustAlias:
    return "MustAlias";
  }
  return "Unknown";
}

namespace {

// Iterative Kosaraju SCC (no recursion depth risk). Returns components
// in arbitrary order; each component lists its node ids.
std::vector<std::vector<NodeId>> computeSccs(
    const std::vector<std::vector<NodeId>> &graph) {
  const uint32_t node_count = static_cast<uint32_t>(graph.size());

  std::vector<char> visited(node_count, 0);
  std::vector<NodeId> finish_order;
  finish_order.reserve(node_count);

  for (NodeId start = 0; start < node_count; ++start) {
    if (visited[start] != 0) {
      continue;
    }
    std::vector<std::pair<NodeId, std::size_t>> stack;
    visited[start] = 1;
    stack.emplace_back(start, 0U);
    while (!stack.empty()) {
      NodeId node = stack.back().first;
      std::size_t &next_index = stack.back().second;
      if (next_index < graph[node].size()) {
        NodeId successor = graph[node][next_index];
        ++next_index;
        if (visited[successor] == 0) {
          visited[successor] = 1;
          stack.emplace_back(successor, 0U);
        }
      } else {
        finish_order.push_back(node);
        stack.pop_back();
      }
    }
  }

  std::vector<std::vector<NodeId>> reverse_graph(node_count);
  for (NodeId node = 0; node < node_count; ++node) {
    for (NodeId successor : graph[node]) {
      reverse_graph[successor].push_back(node);
    }
  }

  std::vector<char> visited_reverse(node_count, 0);
  std::vector<std::vector<NodeId>> components;
  for (auto order_it = finish_order.rbegin(); order_it != finish_order.rend();
       ++order_it) {
    NodeId start = *order_it;
    if (visited_reverse[start] != 0) {
      continue;
    }
    std::vector<NodeId> component;
    std::vector<NodeId> stack;
    stack.push_back(start);
    visited_reverse[start] = 1;
    while (!stack.empty()) {
      NodeId node = stack.back();
      stack.pop_back();
      component.push_back(node);
      for (NodeId predecessor : reverse_graph[node]) {
        if (visited_reverse[predecessor] == 0) {
          visited_reverse[predecessor] = 1;
          stack.push_back(predecessor);
        }
      }
    }
    components.push_back(std::move(component));
  }
  return components;
}

bool isSubset(const SparseBitVector &smaller, const SparseBitVector &larger) {
  bool subset = true;
  smaller.forEachSetBit([&](NodeId bit) {
    if (!larger.test(bit)) {
      subset = false;
    }
  });
  return subset;
}

} // namespace

Analysis::Analysis(Program &program)
    : program_(program), nodeCount_(program.nodeCount()) {
  pointsTo_.resize(nodeCount_);
  parent_.resize(nodeCount_);
  dsuSize_.assign(nodeCount_, 1U);
  outgoing_.resize(nodeCount_);
  triggers_.resize(nodeCount_);
  queued_.assign(nodeCount_, 0);
  for (NodeId i = 0; i < nodeCount_; ++i) {
    parent_[i] = i;
  }
  buildTriggers();
}

void Analysis::buildTriggers() {
  const auto &loads = program_.loadConstraints();
  for (std::size_t i = 0; i < loads.size(); ++i) {
    triggers_[loads[i].ptr].loads.push_back(i);
  }
  const auto &stores = program_.storeConstraints();
  for (std::size_t i = 0; i < stores.size(); ++i) {
    triggers_[stores[i].ptr].stores.push_back(i);
  }
  const auto &geps = program_.gepConstraints();
  for (std::size_t i = 0; i < geps.size(); ++i) {
    triggers_[geps[i].basePtr].geps.push_back(i);
  }
  const auto &calls = program_.callConstraints();
  for (std::size_t i = 0; i < calls.size(); ++i) {
    triggers_[calls[i].callee].calls.push_back(i);
  }
}

NodeId Analysis::findRoot(NodeId x) {
  NodeId root = x;
  while (parent_[root] != root) {
    root = parent_[root];
  }
  while (parent_[x] != x) {
    NodeId next = parent_[x];
    parent_[x] = root;
    x = next;
  }
  return root;
}

NodeId Analysis::findRootConst(NodeId x) const {
  while (parent_[x] != x) {
    x = parent_[x];
  }
  return x;
}

void Analysis::ensureCapacity(uint32_t required) {
  if (required <= nodeCount_) {
    return;
  }
  const uint32_t old_count = nodeCount_;
  nodeCount_ = required;
  pointsTo_.resize(nodeCount_);
  parent_.resize(nodeCount_);
  dsuSize_.resize(nodeCount_, 1U);
  outgoing_.resize(nodeCount_);
  triggers_.resize(nodeCount_);
  queued_.resize(nodeCount_, 0);
  for (NodeId i = old_count; i < nodeCount_; ++i) {
    parent_[i] = i;
  }
}

void Analysis::enqueue(NodeId node) {
  NodeId root = findRoot(node);
  if (queued_[root] == 0) {
    queued_[root] = 1;
    worklist_.push(root);
  }
}

NodeId Analysis::unite(NodeId a, NodeId b) {
  NodeId root_a = findRoot(a);
  NodeId root_b = findRoot(b);
  if (root_a == root_b) {
    return root_a;
  }
  if (dsuSize_[root_a] < dsuSize_[root_b]) {
    std::swap(root_a, root_b);
  }

  parent_[root_b] = root_a;
  dsuSize_[root_a] += dsuSize_[root_b];

  // SCC members are inclusion-equivalent, so their final points-to sets
  // are equal; merging the current (monotonically growing) sets never
  // introduces a relation outside the least fixed point.
  const bool grew = pointsTo_[root_a].unionWith(pointsTo_[root_b]);
  pointsTo_[root_b].clear();

  for (NodeId target : outgoing_[root_b]) {
    outgoing_[root_a].insert(findRoot(target));
  }
  outgoing_[root_b].clear();

  triggers_[root_a].loads.insert(triggers_[root_a].loads.end(),
                                 triggers_[root_b].loads.begin(),
                                 triggers_[root_b].loads.end());
  triggers_[root_a].stores.insert(triggers_[root_a].stores.end(),
                                  triggers_[root_b].stores.begin(),
                                  triggers_[root_b].stores.end());
  triggers_[root_a].geps.insert(triggers_[root_a].geps.end(),
                                triggers_[root_b].geps.begin(),
                                triggers_[root_b].geps.end());
  triggers_[root_a].calls.insert(triggers_[root_a].calls.end(),
                                 triggers_[root_b].calls.begin(),
                                 triggers_[root_b].calls.end());
  triggers_[root_b] = TriggerLists{};

  if (grew) {
    enqueue(root_a);
  }
  return root_a;
}

void Analysis::collapseGroup(const std::vector<NodeId> &members) {
  for (std::size_t i = 1; i < members.size(); ++i) {
    unite(members[0], members[i]);
  }
}

void Analysis::runOfflineCycleElimination() {
  // Hardekopf-Lin offline cycle detection: SCCs of the static Copy
  // constraint graph are provably points-to-equivalent before any
  // dynamic edge exists.
  std::vector<std::vector<NodeId>> graph(nodeCount_);
  for (const CopyConstraint &copy : program_.copyConstraints()) {
    graph[copy.src].push_back(copy.dst);
  }

  std::vector<std::vector<NodeId>> components = computeSccs(graph);
  for (const std::vector<NodeId> &component : components) {
    if (component.size() <= 1U) {
      continue;
    }
    ++stats_.offlineSccGroups;
    stats_.offlineNodesCollapsed += component.size();
    collapseGroup(component);
  }
}

bool Analysis::createsCycle(NodeId from, NodeId to) const {
  std::vector<char> visited(nodeCount_, 0);
  std::queue<NodeId> bfs;
  visited[from] = 1;
  bfs.push(from);
  while (!bfs.empty()) {
    NodeId node = bfs.front();
    bfs.pop();
    if (node == to) {
      return true;
    }
    for (NodeId raw_target : outgoing_[node]) {
      NodeId target = findRootConst(raw_target);
      if (visited[target] == 0) {
        visited[target] = 1;
        bfs.push(target);
      }
    }
  }
  return false;
}

bool Analysis::runOnlineSccSweep() {
  // Online cycle detection: rebuild the current collapsed constraint
  // graph and collapse every SCC that dynamic edges have formed.
  std::vector<std::vector<NodeId>> graph(nodeCount_);
  for (NodeId root = 0; root < nodeCount_; ++root) {
    if (parent_[root] != root) {
      continue;
    }
    for (NodeId raw_target : outgoing_[root]) {
      graph[root].push_back(findRoot(raw_target));
    }
  }

  std::vector<std::vector<NodeId>> components = computeSccs(graph);
  bool collapsed = false;
  for (const std::vector<NodeId> &component : components) {
    if (component.size() <= 1U) {
      continue;
    }
    ++stats_.onlineSccGroups;
    stats_.onlineNodesCollapsed += component.size();
    collapseGroup(component);
    collapsed = true;
  }
  return collapsed;
}

bool Analysis::addEdge(NodeId src, NodeId dst) {
  NodeId source = findRoot(src);
  NodeId destination = findRoot(dst);
  if (source == destination) {
    return false;
  }

  ++stats_.edgeAttempts;
  const bool inserted = outgoing_[source].insert(destination).second;
  if (inserted) {
    ++stats_.uniqueEdges;
  }

  // New edge must carry the source's current set even if the source
  // node will not be re-enqueued.
  if (pointsTo_[destination].unionWith(pointsTo_[source])) {
    enqueue(destination);
  }

  ++stats_.cycleChecks;
  if (inserted && createsCycle(destination, source)) {
    ++stats_.onlineCyclesFound;
    runOnlineSccSweep();
  }
  return inserted;
}

NodeId Analysis::resolveGepTarget(NodeId base, uint32_t fieldIndex,
                                   bool arrayFold) {
  NodeId target = program_.internField(base, fieldIndex, arrayFold);
  ensureCapacity(program_.nodeCount());
  return target;
}

void Analysis::processLoad(const LoadConstraint &constraint) {
  // p = *q: every location o in pts(q) contributes edge o -> p.
  NodeId ptr_root = findRoot(constraint.ptr);
  std::vector<NodeId> objects = pointsTo_[ptr_root].toVector();
  for (NodeId object : objects) {
    addEdge(object, constraint.dst);
  }
}

void Analysis::processStore(const StoreConstraint &constraint) {
  // *p = q: every location o in pts(p) receives edge q -> o.
  NodeId ptr_root = findRoot(constraint.ptr);
  std::vector<NodeId> objects = pointsTo_[ptr_root].toVector();
  for (NodeId object : objects) {
    addEdge(constraint.src, object);
  }
}

void Analysis::processGep(const GepConstraint &constraint) {
  // p = &q->field_k: resolve each base object to its precise slot.
  NodeId base_root = findRoot(constraint.basePtr);
  std::vector<NodeId> bases = pointsTo_[base_root].toVector();
  for (NodeId base : bases) {
    NodeId target =
        resolveGepTarget(base, constraint.fieldIndex, constraint.arrayFold);
    ++stats_.gepResolutions;
    NodeId dst_root = findRoot(constraint.dst);
    if (pointsTo_[dst_root].set(target)) {
      enqueue(dst_root);
    }
  }
}

void Analysis::processCall(const CallConstraint &constraint) {
  // Indirect call discovery: each function object in the callee set
  // yields actual->formal copy edges and a return->result edge.
  NodeId callee_root = findRoot(constraint.callee);
  std::vector<NodeId> targets = pointsTo_[callee_root].toVector();
  for (NodeId function_node : targets) {
    const FunctionInfo *info = program_.findFunction(function_node);
    if (info == nullptr) {
      continue;
    }
    ++stats_.callResolutions;
    const std::size_t argument_count =
        std::min(constraint.args.size(), info->params.size());
    for (std::size_t i = 0; i < argument_count; ++i) {
      if (addEdge(constraint.args[i], info->params[i])) {
        ++stats_.callWiringEdges;
      }
    }
    if (addEdge(info->ret, constraint.result)) {
      ++stats_.callWiringEdges;
    }
  }
}

void Analysis::processNode(NodeId node) {
  NodeId root = findRoot(node);
  ++stats_.worklistSteps;

  // Propagate along all currently known outgoing inclusion edges. The
  // list is snapshotted because dynamic handling below may add edges
  // and online collapse may migrate this node's adjacency.
  std::vector<NodeId> destinations;
  destinations.reserve(outgoing_[root].size());
  for (NodeId target : outgoing_[root]) {
    destinations.push_back(target);
  }
  for (NodeId raw_destination : destinations) {
    NodeId destination = findRoot(raw_destination);
    if (destination == root) {
      continue;
    }
    if (pointsTo_[destination].unionWith(pointsTo_[root])) {
      enqueue(destination);
    }
  }

  // Snapshot trigger indexes: an online SCC collapse during the
  // dynamic edge processing can migrate and clear trigger lists.
  TriggerLists triggers = triggers_[root];
  const auto &loads = program_.loadConstraints();
  for (std::size_t index : triggers.loads) {
    processLoad(loads[index]);
  }
  const auto &stores = program_.storeConstraints();
  for (std::size_t index : triggers.stores) {
    processStore(stores[index]);
  }
  const auto &geps = program_.gepConstraints();
  for (std::size_t index : triggers.geps) {
    processGep(geps[index]);
  }
  const auto &calls = program_.callConstraints();
  for (std::size_t index : triggers.calls) {
    processCall(calls[index]);
  }
}

void Analysis::drainWorklist() {
  while (!worklist_.empty()) {
    NodeId queued_node = worklist_.front();
    worklist_.pop();
    queued_[queued_node] = 0;
    processNode(queued_node);
  }
}

void Analysis::run() {
  stats_ = AnalysisStats{};
  while (!worklist_.empty()) {
    worklist_.pop();
  }
  queued_.assign(nodeCount_, 0);

  runOfflineCycleElimination();

  // Static Copy edges are installed after offline collapse so edges
  // internal to an offline SCC are absorbed by the DSU.
  for (const CopyConstraint &copy : program_.copyConstraints()) {
    addEdge(copy.src, copy.dst);
  }

  for (const AddressOfConstraint &address : program_.addressOfConstraints()) {
    NodeId root = findRoot(address.dst);
    if (pointsTo_[root].set(address.target)) {
      ++stats_.seedBits;
      enqueue(root);
    }
  }

  drainWorklist();

  // Defensive final sweep: any SCC formed after the last online check
  // is collapsed and the worklist is drained to the new fixpoint.
  while (runOnlineSccSweep()) {
    drainWorklist();
  }
}

const SparseBitVector &Analysis::pointsTo(NodeId node) const {
  return pointsTo_[findRootConst(node)];
}

std::vector<NodeId> Analysis::pointsToList(NodeId node) const {
  return pointsTo(node).toVector();
}

AliasResult Analysis::alias(NodeId a, NodeId b) const {
  const SparseBitVector &set_a = pointsTo(a);
  const SparseBitVector &set_b = pointsTo(b);
  if (!set_a.intersects(set_b)) {
    return AliasResult::NoAlias;
  }
  if (set_a.count() == 1U && set_b.count() == 1U) {
    const std::vector<NodeId> only_a = set_a.toVector();
    const std::vector<NodeId> only_b = set_b.toVector();
    if (only_a.size() == 1U && only_b.size() == 1U &&
        only_a[0] == only_b[0]) {
      return AliasResult::MustAlias;
    }
  }
  return AliasResult::MayAlias;
}

bool Analysis::noAlias(NodeId a, NodeId b) const {
  return alias(a, b) == AliasResult::NoAlias;
}

bool Analysis::mayAlias(NodeId a, NodeId b) const {
  return alias(a, b) != AliasResult::NoAlias;
}

bool Analysis::mustAlias(NodeId a, NodeId b) const {
  return alias(a, b) == AliasResult::MustAlias;
}

bool Analysis::pointsToEquivalent(NodeId a, NodeId b) const {
  return findRootConst(a) == findRootConst(b);
}

ClosureReport Analysis::verifyClosure() const {
  ClosureReport report;

  for (std::size_t i = 0; i < program_.addressOfConstraints().size(); ++i) {
    const AddressOfConstraint &c = program_.addressOfConstraints()[i];
    if (!pointsTo(c.dst).test(c.target)) {
      report.ok = false;
      report.violations.push_back("AddressOf#" + std::to_string(i) +
                                  " missing target " +
                                  std::to_string(c.target));
    }
  }

  for (std::size_t i = 0; i < program_.copyConstraints().size(); ++i) {
    const CopyConstraint &c = program_.copyConstraints()[i];
    if (!isSubset(pointsTo(c.src), pointsTo(c.dst))) {
      report.ok = false;
      report.violations.push_back("Copy#" + std::to_string(i) +
                                  " inclusion not closed");
    }
  }

  for (std::size_t i = 0; i < program_.loadConstraints().size(); ++i) {
    const LoadConstraint &c = program_.loadConstraints()[i];
    for (NodeId object : pointsTo(c.ptr).toVector()) {
      if (!isSubset(pointsTo(object), pointsTo(c.dst))) {
        report.ok = false;
        report.violations.push_back("Load#" + std::to_string(i) +
                                    " through object " +
                                    std::to_string(object) +
                                    " not closed");
      }
    }
  }

  for (std::size_t i = 0; i < program_.storeConstraints().size(); ++i) {
    const StoreConstraint &c = program_.storeConstraints()[i];
    for (NodeId object : pointsTo(c.ptr).toVector()) {
      if (!isSubset(pointsTo(c.src), pointsTo(object))) {
        report.ok = false;
        report.violations.push_back("Store#" + std::to_string(i) +
                                    " into object " +
                                    std::to_string(object) +
                                    " not closed");
      }
    }
  }

  for (std::size_t i = 0; i < program_.gepConstraints().size(); ++i) {
    const GepConstraint &c = program_.gepConstraints()[i];
    for (NodeId base : pointsTo(c.basePtr).toVector()) {
      NodeId target =
          program_.findField(base, c.fieldIndex, c.arrayFold);
      if (target == INVALID_NODE || !pointsTo(c.dst).test(target)) {
        report.ok = false;
        report.violations.push_back("Gep#" + std::to_string(i) +
                                    " field slot for base " +
                                    std::to_string(base) +
                                    " missing");
      }
    }
  }

  for (std::size_t i = 0; i < program_.callConstraints().size(); ++i) {
    const CallConstraint &c = program_.callConstraints()[i];
    for (NodeId function_node : pointsTo(c.callee).toVector()) {
      const FunctionInfo *info = program_.findFunction(function_node);
      if (info == nullptr) {
        continue;
      }
      const std::size_t argument_count =
          std::min(c.args.size(), info->params.size());
      for (std::size_t arg = 0; arg < argument_count; ++arg) {
        if (!isSubset(pointsTo(c.args[arg]), pointsTo(info->params[arg]))) {
          report.ok = false;
          report.violations.push_back("Call#" + std::to_string(i) +
                                      " argument " +
                                      std::to_string(arg) +
                                      " wiring not closed");
        }
      }
      if (!isSubset(pointsTo(info->ret), pointsTo(c.result))) {
        report.ok = false;
        report.violations.push_back("Call#" + std::to_string(i) +
                                    " return wiring not closed");
      }
    }
  }

  return report;
}

} // namespace ptan
