#pragma once

#include "cgv2/psi.hpp"
#include "cgv2/types.hpp"

#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cgv2 {

class CgroupTree;
class Governor;

struct ProcessInfo {
  Pid pid = 0;
  int oomScoreAdj = 0;
  Bytes memoryBytes = 0;
};

struct NodeStats {
  Bytes localBytes = 0;
  Bytes subtreeBytes = 0;
  std::uint64_t localProcesses = 0;
  std::uint64_t subtreeProcesses = 0;
};

struct EffectiveProtection {
  Bytes configuredMin = 0;
  Bytes effectiveMin = 0;
  Bytes configuredLow = 0;
  Bytes effectiveLow = 0;
};

class CgroupError : public std::logic_error {
 public:
  using std::logic_error::logic_error;
};

class HierarchyError : public CgroupError {
 public:
  using CgroupError::CgroupError;
};

class ControllerError : public CgroupError {
 public:
  using CgroupError::CgroupError;
};

class InvariantError : public CgroupError {
 public:
  using CgroupError::CgroupError;
};

class NotFoundError : public CgroupError {
 public:
  using CgroupError::CgroupError;
};

class OverflowError : public CgroupError {
 public:
  using CgroupError::CgroupError;
};

// A node of a cgroup v2 hierarchy.  Nodes are owned by the tree and are
// invalidated when removed.
class Node {
 public:
  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;

  const std::string& name() const noexcept { return name_; }
  std::string path() const;
  Node* parent() noexcept { return parent_; }
  const Node* parent() const noexcept { return parent_; }
  const std::vector<std::unique_ptr<Node>>& children() const noexcept {
    return children_;
  }
  bool isRoot() const noexcept { return parent_ == nullptr; }
  bool isLeaf() const noexcept { return children_.empty(); }

  // memory.current as exposed by cgroup v2: the total usage of this node and
  // all of its descendants.
  Bytes current() const noexcept { return subtreeBytes_; }
  Bytes baseUsage() const noexcept { return baseBytes_; }
  Bytes directUsage() const noexcept { return baseBytes_ + processBytes_; }
  Bytes memoryHigh() const noexcept { return memoryHigh_; }
  Bytes memoryMax() const noexcept { return memoryMax_; }
  Bytes memoryMin() const noexcept { return memoryMin_; }
  Bytes memoryLow() const noexcept { return memoryLow_; }
  bool oomGroup() const noexcept { return oomGroup_; }

  const PressureSnapshot& psi() const noexcept { return psi_; }
  PressureState pressureState() const noexcept { return pressureState_; }

  ControllerMask subtreeControllers() const noexcept {
    return subtreeControllers_;
  }
  ControllerMask availableControllers() const noexcept;
  bool hasController(Controller controller) const noexcept;

  const std::map<Pid, ProcessInfo>& processes() const noexcept {
    return processes_;
  }
  std::size_t directProcessCount() const noexcept { return processes_.size(); }
  std::uint64_t subtreeProcessCount() const noexcept {
    return subtreeProcesses_;
  }
  NodeStats stats() const noexcept;

 private:
  friend class CgroupTree;
  friend class Governor;

  Node(std::string name, Node* parent);

  std::string name_;
  Node* parent_ = nullptr;
  std::vector<std::unique_ptr<Node>> children_;
  std::map<Pid, ProcessInfo> processes_;

  Bytes baseBytes_ = 0U;
  Bytes processBytes_ = 0U;
  Bytes subtreeBytes_ = 0U;
  std::uint64_t subtreeProcesses_ = 0U;

  Bytes memoryMin_ = 0U;
  Bytes memoryLow_ = 0U;
  Bytes memoryHigh_ = kUnlimited;
  Bytes memoryMax_ = kUnlimited;
  bool oomGroup_ = false;

  ControllerMask subtreeControllers_ = 0U;
  PressureSnapshot psi_{};
  PressureState pressureState_ = PressureState::Normal;
};

class CgroupTree {
 public:
  CgroupTree();
  CgroupTree(const CgroupTree&) = delete;
  CgroupTree& operator=(const CgroupTree&) = delete;

  Node& root() noexcept { return *root_; }
  const Node& root() const noexcept { return *root_; }

  Node* find(std::string_view path);
  const Node* find(std::string_view path) const;

  // Creates a child cgroup.  Non-root parents with direct processes are
  // rejected (No Internal Processes).
  Node* createChild(Node* parent, std::string_view name);

  // Removal is allowed only for empty leaves with no tasks and no accounted
  // memory.  This mirrors rmdir(2) failing with EBUSY.
  void removeNode(Node* node);

  void attachProcess(Node* node, Pid pid, int oomScoreAdj = 0,
                     Bytes memoryBytes = 0U);
  void detachProcess(Pid pid);
  void moveProcess(Pid pid, Node* target);

  ProcessInfo* findProcess(Pid pid) noexcept;
  const ProcessInfo* findProcess(Pid pid) const noexcept;
  Node* processNode(Pid pid) noexcept;
  const Node* processNode(Pid pid) const noexcept;
  std::size_t processCount() const noexcept { return processIndex_.size(); }

  void setBaseUsage(Node* node, Bytes bytes);
  void setProcessMemoryBytes(Pid pid, Bytes bytes);
  void setProcessOomScoreAdj(Pid pid, int oomScoreAdj);

  void setMemoryMin(Node* node, Bytes bytes);
  void setMemoryLow(Node* node, Bytes bytes);
  void setMemoryHigh(Node* node, Bytes bytes);
  void setMemoryMax(Node* node, Bytes bytes);
  void setOomGroup(Node* node, bool enabled);
  void setPsi(Node* node, PressureSnapshot snapshot);

  void enableSubtreeController(Node* node, Controller controller);
  void disableSubtreeController(Node* node, Controller controller);

  NodeStats stats(const Node* node) const;
  EffectiveProtection effectiveProtection(const Node* node) const;

  Bytes totalBytes() const noexcept { return root_->subtreeBytes_; }
  std::uint64_t totalProcesses() const noexcept {
    return root_->subtreeProcesses_;
  }

  // Full structural audit: parent/child links, unique names, cached
  // aggregates, process index, controller delegation and protection bounds.
  void verifyConservation() const;

 private:
  Node* findMutable(std::string_view path);
  void recompute(Node* node);
  void refreshUpward(Node* node);
  void validateProcessTarget(const Node* node) const;
  void checkMemoryController(const Node* node) const;
  void ensureSubtreeRoom(const Node* node, Bytes delta,
                         const char* context) const;

  std::unique_ptr<Node> root_;
  std::unordered_map<Pid, Node*> processIndex_;
};

// Builds "/a/b" style paths using the node's parent chain.
std::string makeNodePath(const Node& node);

}  // namespace cgv2
