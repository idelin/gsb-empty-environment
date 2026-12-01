#include "cgv2/cgroup_tree.hpp"

#include "cgv2/protection.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <sstream>
#include <utility>

namespace cgv2 {
namespace {

Bytes checkedAdd(Bytes lhs, Bytes rhs, const char* context) {
  if (lhs > kU64Max - rhs) {
    throw OverflowError(std::string("byte accounting overflow in ") + context);
  }
  return lhs + rhs;
}

std::uint64_t checkedAddCount(std::uint64_t lhs, std::uint64_t rhs,
                              const char* context) {
  if (lhs > kU64Max - rhs) {
    throw OverflowError(std::string("process accounting overflow in ") + context);
  }
  return lhs + rhs;
}

}  // namespace

Node::Node(std::string name, Node* parent)
    : name_(std::move(name)), parent_(parent) {}

std::string makeNodePath(const Node& node) {
  if (node.isRoot()) {
    return "/";
  }
  std::vector<const Node*> chain;
  const Node* current = &node;
  while (!current->isRoot()) {
    chain.push_back(current);
    current = current->parent();
  }
  std::string result;
  for (auto iterator = chain.rbegin(); iterator != chain.rend(); ++iterator) {
    result.push_back('/');
    result.append((*iterator)->name());
  }
  return result;
}

std::string Node::path() const { return makeNodePath(*this); }

ControllerMask Node::availableControllers() const noexcept {
  if (isRoot()) {
    return kAllControllers;
  }
  return parent_->subtreeControllers_;
}

bool Node::hasController(Controller controller) const noexcept {
  if (isRoot()) {
    return true;
  }
  return hasBit(availableControllers(), controller);
}

NodeStats Node::stats() const noexcept {
  NodeStats result;
  result.localBytes = directUsage();
  result.subtreeBytes = subtreeBytes_;
  result.localProcesses = static_cast<std::uint64_t>(processes_.size());
  result.subtreeProcesses = subtreeProcesses_;
  return result;
}

CgroupTree::CgroupTree()
    : root_(std::unique_ptr<Node>(new Node("/", nullptr))) {
  // The library treats the root as fully delegated so that embedders can
  // hand controllers to children explicitly when desired.
  root_->subtreeControllers_ = kAllControllers;
}

Node* CgroupTree::findMutable(std::string_view path) {
  if (path.empty()) {
    throw NotFoundError("empty cgroup path");
  }
  if (path == "/") {
    return root_.get();
  }
  if (path.front() != '/') {
    throw NotFoundError("cgroup path must be absolute: " + std::string(path));
  }

  Node* current = root_.get();
  std::size_t position = 1U;
  while (position < path.size()) {
    const std::size_t slash = path.find('/', position);
    const std::size_t length =
        slash == std::string_view::npos ? path.size() - position
                                        : slash - position;
    if (length == 0U) {
      throw NotFoundError("invalid cgroup path: " + std::string(path));
    }
    const std::string_view component = path.substr(position, length);
    Node* next = nullptr;
    for (const std::unique_ptr<Node>& child : current->children_) {
      if (child->name_ == component) {
        next = child.get();
        break;
      }
    }
    if (next == nullptr) {
      throw NotFoundError("no such cgroup: " + std::string(path));
    }
    current = next;
    if (slash == std::string_view::npos) {
      break;
    }
    position = slash + 1U;
  }
  return current;
}

Node* CgroupTree::find(std::string_view path) { return findMutable(path); }

const Node* CgroupTree::find(std::string_view path) const {
  if (path.empty()) {
    throw NotFoundError("empty cgroup path");
  }
  if (path == "/") {
    return root_.get();
  }
  if (path.front() != '/') {
    throw NotFoundError("cgroup path must be absolute: " + std::string(path));
  }

  const Node* current = root_.get();
  std::size_t position = 1U;
  while (position < path.size()) {
    const std::size_t slash = path.find('/', position);
    const std::size_t length =
        slash == std::string_view::npos ? path.size() - position
                                        : slash - position;
    if (length == 0U) {
      throw NotFoundError("invalid cgroup path: " + std::string(path));
    }
    const std::string_view component = path.substr(position, length);
    const Node* next = nullptr;
    for (const std::unique_ptr<Node>& child : current->children_) {
      if (child->name_ == component) {
        next = child.get();
        break;
      }
    }
    if (next == nullptr) {
      throw NotFoundError("no such cgroup: " + std::string(path));
    }
    current = next;
    if (slash == std::string_view::npos) {
      break;
    }
    position = slash + 1U;
  }
  return current;
}

Node* CgroupTree::createChild(Node* parent, std::string_view name) {
  if (parent == nullptr) {
    throw HierarchyError("createChild: null parent");
  }
  if (name.empty()) {
    throw HierarchyError("createChild: empty name");
  }
  if (name.find('/') != std::string_view::npos) {
    throw HierarchyError("createChild: name must not contain '/'");
  }
  for (const std::unique_ptr<Node>& child : parent->children_) {
    if (child->name_ == name) {
      throw HierarchyError("createChild: duplicate child name '" +
                           std::string(name) + "'");
    }
  }
  if (!parent->isRoot() && parent->directProcessCount() != 0U) {
    throw HierarchyError(
        "No Internal Processes: cannot create a child under cgroup '" +
        parent->path() + "' which contains processes");
  }

  parent->children_.push_back(
      std::unique_ptr<Node>(new Node(std::string(name), parent)));
  Node* created = parent->children_.back().get();
  // Delegation is inherited by default.  An embedder can still revoke a
  // controller explicitly with disableSubtreeController() while the cgroup
  // has no children.
  created->subtreeControllers_ = parent->subtreeControllers_;
  refreshUpward(parent);
  return created;
}

void CgroupTree::removeNode(Node* node) {
  if (node == nullptr) {
    throw HierarchyError("removeNode: null node");
  }
  if (node->isRoot()) {
    throw HierarchyError("removeNode: the root cgroup cannot be removed");
  }
  if (!node->isLeaf()) {
    throw HierarchyError("removeNode: cgroup '" + node->path() +
                         "' still has children");
  }
  if (node->directProcessCount() != 0U) {
    throw HierarchyError("removeNode: cgroup '" + node->path() +
                         "' still contains processes");
  }
  if (node->current() != 0U) {
    throw HierarchyError("removeNode: cgroup '" + node->path() +
                         "' still has accounted memory");
  }

  Node* parent = node->parent_;
  auto iterator =
      std::find_if(parent->children_.begin(), parent->children_.end(),
                   [node](const std::unique_ptr<Node>& candidate) {
                     return candidate.get() == node;
                   });
  if (iterator == parent->children_.end()) {
    throw InvariantError("removeNode: child not linked to its parent");
  }
  parent->children_.erase(iterator);
  refreshUpward(parent);
}

void CgroupTree::validateProcessTarget(const Node* node) const {
  if (node == nullptr) {
    throw HierarchyError("process target is null");
  }
  if (!node->isRoot() && !node->children_.empty()) {
    throw HierarchyError(
        "No Internal Processes: cgroup '" + node->path() +
        "' has children and cannot accept processes");
  }
}

void CgroupTree::ensureSubtreeRoom(const Node* node, Bytes delta,
                                   const char* context) const {
  if (delta == 0U) {
    return;
  }
  for (const Node* current = node; current != nullptr;
       current = current->parent_) {
    if (current->subtreeBytes_ > kU64Max - delta) {
      throw OverflowError(std::string("subtree accounting overflow in ") +
                          context);
    }
  }
}

void CgroupTree::attachProcess(Node* node, Pid pid, int oomScoreAdj,
                               Bytes memoryBytes) {
  if (pid <= 0) {
    throw HierarchyError("process id must be positive");
  }
  if (oomScoreAdj < kMinOomScoreAdj || oomScoreAdj > kMaxOomScoreAdj) {
    throw HierarchyError("oom_score_adj outside [-1000, 1000]");
  }
  validateProcessTarget(node);
  if (processIndex_.count(pid) != 0U) {
    throw HierarchyError("process " + std::to_string(pid) +
                         " is already attached");
  }
  if (node->processBytes_ > kU64Max - memoryBytes) {
    throw OverflowError("process memory accounting overflow");
  }
  if (node->directUsage() > kU64Max - memoryBytes) {
    throw OverflowError("direct memory accounting overflow");
  }
  ensureSubtreeRoom(node, memoryBytes, "process attach");

  ProcessInfo info;
  info.pid = pid;
  info.oomScoreAdj = oomScoreAdj;
  info.memoryBytes = memoryBytes;
  node->processes_.emplace(pid, info);
  node->processBytes_ += memoryBytes;
  processIndex_.emplace(pid, node);
  refreshUpward(node);
}

void CgroupTree::detachProcess(Pid pid) {
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    throw NotFoundError("process " + std::to_string(pid) + " is not attached");
  }
  Node* node = iterator->second;
  const auto process = node->processes_.find(pid);
  if (process == node->processes_.end()) {
    throw InvariantError("process index and cgroup process list diverged");
  }
  node->processBytes_ -= process->second.memoryBytes;
  node->processes_.erase(process);
  processIndex_.erase(iterator);
  refreshUpward(node);
}

void CgroupTree::moveProcess(Pid pid, Node* target) {
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    throw NotFoundError("process " + std::to_string(pid) + " is not attached");
  }
  Node* source = iterator->second;
  validateProcessTarget(target);
  if (source == target) {
    return;
  }
  if (target->processes_.count(pid) != 0U) {
    throw InvariantError("target cgroup already contains the process");
  }
  const auto process = source->processes_.find(pid);
  if (process == source->processes_.end()) {
    throw InvariantError("process index and cgroup process list diverged");
  }
  if (target->processBytes_ > kU64Max - process->second.memoryBytes) {
    throw OverflowError("process migration memory accounting overflow");
  }
  bool targetIsAncestorOfSource = false;
  for (Node* current = source; current != nullptr;
       current = current->parent_) {
    if (current == target) {
      targetIsAncestorOfSource = true;
      break;
    }
  }
  if (!targetIsAncestorOfSource) {
    ensureSubtreeRoom(target, process->second.memoryBytes,
                      "process migration");
  }

  const ProcessInfo info = process->second;
  source->processBytes_ -= info.memoryBytes;
  source->processes_.erase(process);
  target->processes_.emplace(pid, info);
  target->processBytes_ += info.memoryBytes;
  iterator->second = target;

  refreshUpward(source);
  refreshUpward(target);
}

ProcessInfo* CgroupTree::findProcess(Pid pid) noexcept {
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    return nullptr;
  }
  auto process = iterator->second->processes_.find(pid);
  return process == iterator->second->processes_.end() ? nullptr
                                                       : &process->second;
}

const ProcessInfo* CgroupTree::findProcess(Pid pid) const noexcept {
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    return nullptr;
  }
  const auto process = iterator->second->processes_.find(pid);
  return process == iterator->second->processes_.end() ? nullptr
                                                       : &process->second;
}

Node* CgroupTree::processNode(Pid pid) noexcept {
  const auto iterator = processIndex_.find(pid);
  return iterator == processIndex_.end() ? nullptr : iterator->second;
}

const Node* CgroupTree::processNode(Pid pid) const noexcept {
  const auto iterator = processIndex_.find(pid);
  return iterator == processIndex_.end() ? nullptr : iterator->second;
}

void CgroupTree::setBaseUsage(Node* node, Bytes bytes) {
  if (node == nullptr) {
    throw HierarchyError("setBaseUsage: null node");
  }
  if (node->processBytes_ > kU64Max - bytes) {
    throw OverflowError("base memory accounting overflow");
  }
  if (bytes > node->baseBytes_) {
    ensureSubtreeRoom(node, bytes - node->baseBytes_, "base usage");
  }
  node->baseBytes_ = bytes;
  refreshUpward(node);
}

void CgroupTree::setProcessMemoryBytes(Pid pid, Bytes bytes) {
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    throw NotFoundError("process " + std::to_string(pid) + " is not attached");
  }
  Node* node = iterator->second;
  const auto process = node->processes_.find(pid);
  if (process == node->processes_.end()) {
    throw InvariantError("process index and cgroup process list diverged");
  }
  const Bytes oldBytes = process->second.memoryBytes;
  const Bytes otherProcessBytes = node->processBytes_ - oldBytes;
  if (otherProcessBytes > kU64Max - bytes) {
    throw OverflowError("process memory accounting overflow");
  }
  if (node->baseBytes_ > kU64Max - (otherProcessBytes + bytes)) {
    throw OverflowError("direct memory accounting overflow");
  }
  if (bytes > oldBytes) {
    ensureSubtreeRoom(node, bytes - oldBytes, "process usage");
  }
  process->second.memoryBytes = bytes;
  node->processBytes_ = otherProcessBytes + bytes;
  refreshUpward(node);
}

void CgroupTree::setProcessOomScoreAdj(Pid pid, int oomScoreAdj) {
  if (oomScoreAdj < kMinOomScoreAdj || oomScoreAdj > kMaxOomScoreAdj) {
    throw HierarchyError("oom_score_adj outside [-1000, 1000]");
  }
  const auto iterator = processIndex_.find(pid);
  if (iterator == processIndex_.end()) {
    throw NotFoundError("process " + std::to_string(pid) + " is not attached");
  }
  auto process = iterator->second->processes_.find(pid);
  if (process == iterator->second->processes_.end()) {
    throw InvariantError("process index and cgroup process list diverged");
  }
  process->second.oomScoreAdj = oomScoreAdj;
}

void CgroupTree::checkMemoryController(const Node* node) const {
  if (node == nullptr) {
    throw HierarchyError("memory setting: null node");
  }
  if (!node->hasController(Controller::Memory)) {
    throw ControllerError("memory controller is not delegated to cgroup '" +
                          node->path() + "'");
  }
}

void CgroupTree::setMemoryMin(Node* node, Bytes bytes) {
  checkMemoryController(node);
  node->memoryMin_ = bytes;
}

void CgroupTree::setMemoryLow(Node* node, Bytes bytes) {
  checkMemoryController(node);
  node->memoryLow_ = bytes;
}

void CgroupTree::setMemoryHigh(Node* node, Bytes bytes) {
  checkMemoryController(node);
  node->memoryHigh_ = bytes;
}

void CgroupTree::setMemoryMax(Node* node, Bytes bytes) {
  checkMemoryController(node);
  node->memoryMax_ = bytes;
}

void CgroupTree::setOomGroup(Node* node, bool enabled) {
  checkMemoryController(node);
  node->oomGroup_ = enabled;
}

void CgroupTree::setPsi(Node* node, PressureSnapshot snapshot) {
  if (node == nullptr) {
    throw HierarchyError("setPsi: null node");
  }
  node->psi_ = snapshot;
}

void CgroupTree::enableSubtreeController(Node* node, Controller controller) {
  if (node == nullptr) {
    throw HierarchyError("enableSubtreeController: null node");
  }
  if (!node->isRoot()) {
    if (node->directProcessCount() != 0U) {
      throw HierarchyError(
          "No Internal Processes: cannot enable controllers on cgroup '" +
          node->path() + "' with direct processes");
    }
    if (!hasBit(node->availableControllers(), controller)) {
      throw ControllerError("controller is not delegated by parent of '" +
                            node->path() + "'");
    }
  }
  node->subtreeControllers_ =
      static_cast<ControllerMask>(node->subtreeControllers_ |
                                  controllerBit(controller));
}

void CgroupTree::disableSubtreeController(Node* node, Controller controller) {
  if (node == nullptr) {
    throw HierarchyError("disableSubtreeController: null node");
  }
  if (!hasBit(node->subtreeControllers_, controller)) {
    throw ControllerError("controller is not enabled in subtree_control of '" +
                          node->path() + "'");
  }
  if (!node->children_.empty()) {
    throw HierarchyError(
        "cannot disable a subtree controller while children exist under '" +
        node->path() + "'");
  }
  node->subtreeControllers_ = static_cast<ControllerMask>(
      node->subtreeControllers_ & static_cast<ControllerMask>(
                                      ~controllerBit(controller)));
}

NodeStats CgroupTree::stats(const Node* node) const {
  if (node == nullptr) {
    throw HierarchyError("stats: null node");
  }
  return node->stats();
}

EffectiveProtection CgroupTree::effectiveProtection(const Node* node) const {
  if (node == nullptr) {
    throw HierarchyError("effectiveProtection: null node");
  }
  return cgv2::effectiveProtection(*node);
}

void CgroupTree::recompute(Node* node) {
  Bytes bytes = node->baseBytes_;
  std::uint64_t processBytes = 0U;
  for (const auto& entry : node->processes_) {
    processBytes =
        checkedAdd(processBytes, entry.second.memoryBytes, "process usage");
  }
  bytes = checkedAdd(bytes, processBytes, "direct usage");
  std::uint64_t processCount =
      static_cast<std::uint64_t>(node->processes_.size());
  for (const std::unique_ptr<Node>& child : node->children_) {
    bytes = checkedAdd(bytes, child->subtreeBytes_, "subtree usage");
    processCount =
        checkedAddCount(processCount, child->subtreeProcesses_,
                        "subtree process count");
  }
  node->processBytes_ = processBytes;
  node->subtreeBytes_ = bytes;
  node->subtreeProcesses_ = processCount;
}

void CgroupTree::refreshUpward(Node* node) {
  for (Node* current = node; current != nullptr; current = current->parent_) {
    recompute(current);
  }
}

void CgroupTree::verifyConservation() const {
  std::uint64_t totalProcesses = 0U;
  Bytes totalBytes = 0U;
  std::uint64_t indexedProcesses = 0U;

  for (const auto& entry : processIndex_) {
    if (entry.second == nullptr) {
      throw InvariantError("process index contains a null cgroup");
    }
    if (entry.second->processes_.count(entry.first) == 0U) {
      throw InvariantError("process index points to a cgroup without the pid");
    }
    ++indexedProcesses;
  }

  std::function<Bytes(const Node&)> audit = [&](const Node& node) -> Bytes {
    if (!node.isRoot() && node.parent_ == nullptr) {
      throw InvariantError("non-root node without a parent");
    }
    if (!node.isRoot()) {
      if (!hasBit(node.availableControllers(),
                  Controller::Memory) &&
          (node.memoryMin_ != 0U || node.memoryLow_ != 0U ||
           node.memoryHigh_ != kUnlimited || node.memoryMax_ != kUnlimited ||
           node.oomGroup_)) {
        throw InvariantError("memory settings exist without a delegated "
                             "memory controller");
      }
      if ((node.subtreeControllers_ &
           static_cast<ControllerMask>(~node.availableControllers())) != 0U) {
        throw InvariantError("subtree controller was not delegated at '" +
                             node.path() + "'");
      }
    }

    for (const std::unique_ptr<Node>& child : node.children_) {
      if (child == nullptr) {
        throw InvariantError("null child pointer");
      }
      if (child->parent_ != &node) {
        throw InvariantError("child parent pointer mismatch at '" +
                             child->path() + "'");
      }
    }
    for (std::size_t index = 0U; index < node.children_.size(); ++index) {
      for (std::size_t other = index + 1U; other < node.children_.size();
           ++other) {
        if (node.children_[index]->name_ == node.children_[other]->name_) {
          throw InvariantError("duplicate sibling name under '" +
                               node.path() + "'");
        }
      }
    }

    Bytes processSum = 0U;
    Bytes expectedBytes = node.baseBytes_;
    std::uint64_t expectedProcesses = 0U;
    for (const auto& entry : node.processes_) {
      const ProcessInfo& info = entry.second;
      if (info.pid != entry.first) {
        throw InvariantError("process map key and pid mismatch");
      }
      if (info.oomScoreAdj < kMinOomScoreAdj ||
          info.oomScoreAdj > kMaxOomScoreAdj) {
        throw InvariantError("oom_score_adj outside the valid range");
      }
      const auto index = processIndex_.find(info.pid);
      if (index == processIndex_.end() || index->second != &node) {
        throw InvariantError("process index mismatch for pid " +
                             std::to_string(info.pid));
      }
      expectedBytes =
          checkedAdd(expectedBytes, info.memoryBytes, "audit process usage");
      processSum =
          checkedAdd(processSum, info.memoryBytes, "audit process usage");
      expectedProcesses =
          checkedAddCount(expectedProcesses, 1U, "audit process count");
    }

    for (const std::unique_ptr<Node>& child : node.children_) {
      const Bytes childBytes = audit(*child);
      expectedBytes =
          checkedAdd(expectedBytes, childBytes, "audit child usage");
      expectedProcesses =
          checkedAddCount(expectedProcesses, child->subtreeProcesses_,
                          "audit child process count");
    }

    if (node.processBytes_ != processSum) {
      throw InvariantError("direct process usage cache diverged at '" +
                           node.path() + "'");
    }
    if (expectedBytes != node.subtreeBytes_) {
      throw InvariantError("subtree memory aggregate diverged at '" +
                           node.path() + "'");
    }
    if (expectedProcesses != node.subtreeProcesses_) {
      throw InvariantError("subtree process aggregate diverged at '" +
                           node.path() + "'");
    }
    if (node.isLeaf() && node.subtreeProcesses_ !=
                             static_cast<std::uint64_t>(node.processes_.size())) {
      throw InvariantError("leaf process aggregate diverged");
    }

    const EffectiveProtection protection = cgv2::effectiveProtection(node);
    if (protection.effectiveMin > protection.configuredMin ||
        protection.effectiveLow > protection.configuredLow) {
      throw InvariantError("effective protection exceeds configured value at '" +
                           node.path() + "'");
    }
    Bytes childMinSum = 0U;
    Bytes childLowSum = 0U;
    for (const std::unique_ptr<Node>& child : node.children_) {
      const EffectiveProtection childProtection =
          cgv2::effectiveProtection(*child);
      childMinSum =
          checkedAdd(childMinSum, childProtection.effectiveMin,
                     "effective memory.min sum");
      childLowSum =
          checkedAdd(childLowSum, childProtection.effectiveLow,
                     "effective memory.low sum");
    }
    if (childMinSum > protection.effectiveMin) {
      throw InvariantError("children effective memory.min exceed parent at '" +
                           node.path() + "'");
    }
    if (childLowSum > protection.effectiveLow) {
      throw InvariantError("children effective memory.low exceed parent at '" +
                           node.path() + "'");
    }

    if (node.isRoot()) {
      totalBytes = expectedBytes;
      totalProcesses = expectedProcesses;
    }
    return expectedBytes;
  };

  const Bytes auditedBytes = audit(*root_);
  if (auditedBytes != totalBytes) {
    throw InvariantError("root byte aggregate diverged");
  }
  if (totalProcesses != indexedProcesses) {
    throw InvariantError("process index count diverged");
  }
}

}  // namespace cgv2
