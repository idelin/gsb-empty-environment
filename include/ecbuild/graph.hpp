#pragma once

#include "ecbuild/digest.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ecbuild {

using NodeId = std::uint64_t;
using FileId = NodeId;
using ActionId = NodeId;

inline constexpr NodeId invalidNode = 0;

class DependencyCycleError : public std::runtime_error {
public:
  DependencyCycleError(std::string message, std::vector<ActionId> cycle)
      : std::runtime_error(std::move(message)), cycle_(std::move(cycle)) {}

  const std::vector<ActionId>& cycle() const noexcept { return cycle_; }

private:
  std::vector<ActionId> cycle_;
};

struct FileNode {
  FileId id = invalidNode;
  std::string path;
  // The most recently observed digest.  For a source this is refreshed from
  // disk at the start of a build; for a generated file it is refreshed after
  // its producer finishes.
  std::optional<Digest> contentDigest;
  std::optional<ActionId> producer;
  std::set<ActionId> staticConsumers;
  std::set<ActionId> dynamicConsumers;
};

struct ActionNode {
  ActionId id = invalidNode;
  std::string name;
  std::vector<FileId> staticInputs;
  std::vector<FileId> dynamicInputs;
  std::vector<FileId> outputs;

  // Snapshot from the last successful execution.  Both maps use file IDs and
  // therefore compare content, not timestamps.
  std::map<FileId, Digest> inputDigests;
  std::map<FileId, Digest> outputDigests;
  bool built = false;
};

// A directed bipartite graph of file and action nodes.  File -> action edges
// are inputs, action -> file edges are outputs.  The implementation also
// maintains the induced action dependency graph so that a cycle can be
// rejected atomically before any edge is committed.
//
// The graph itself is not internally synchronized.  BuildEngine serializes
// access; direct users that mutate it from multiple threads must provide their
// own synchronization.
class DynamicDependencyGraph {
public:
  struct ActionDeclaration {
    std::string name;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
  };

  DynamicDependencyGraph() = default;
  DynamicDependencyGraph(const DynamicDependencyGraph&) = delete;
  DynamicDependencyGraph& operator=(const DynamicDependencyGraph&) = delete;

  FileId addFile(const std::string& path) {
    if (path.empty()) {
      throw std::invalid_argument("file path must not be empty");
    }
    return ensureFile(path, nullptr);
  }

  ActionId addAction(const ActionDeclaration& declaration) {
    if (declaration.name.empty()) {
      throw std::invalid_argument("action name must not be empty");
    }
    if (actionNames_.find(declaration.name) != actionNames_.end()) {
      throw std::invalid_argument("duplicate action name '" +
                                  declaration.name + "'");
    }

    std::vector<FileId> createdFiles;
    auto cleanup = [&]() {
      for (FileId id : createdFiles) {
        const auto fileIt = files_.find(id);
        if (fileIt != files_.end()) {
          pathToFile_.erase(fileIt->second.path);
          files_.erase(fileIt);
        }
      }
    };

    std::vector<FileId> inputIds;
    inputIds.reserve(declaration.inputs.size());
    for (const std::string& path : declaration.inputs) {
      inputIds.push_back(ensureFile(path, &createdFiles));
    }
    inputIds = uniqueIds(inputIds);

    std::vector<FileId> outputIds;
    outputIds.reserve(declaration.outputs.size());
    std::set<FileId> seenOutputs;
    for (const std::string& path : declaration.outputs) {
      const FileId id = ensureFile(path, &createdFiles);
      if (!seenOutputs.insert(id).second) {
        cleanup();
        throw std::invalid_argument("duplicate output '" + path +
                                    "' in action '" + declaration.name + "'");
      }
      if (files_.at(id).producer.has_value()) {
        cleanup();
        throw std::invalid_argument("file '" + path +
                                    "' already has a producer action");
      }
      outputIds.push_back(id);
    }

    for (FileId input : inputIds) {
      if (seenOutputs.find(input) != seenOutputs.end()) {
        cleanup();
        throw DependencyCycleError(
            "action '" + declaration.name +
                "' declares one of its own outputs as an input",
            {});
      }
    }

    // Validate the complete set of edges implied by this declaration before
    // mutating producers or consumers.
    const ActionId newActionId = nextActionId_;
    std::map<ActionId, std::set<ActionId>> hypothetical = actionDependencies_;
    hypothetical[newActionId];

    for (FileId input : inputIds) {
      if (files_.at(input).producer.has_value()) {
        hypothetical[newActionId].insert(*files_.at(input).producer);
      }
    }

    for (FileId output : outputIds) {
      const FileNode& file = files_.at(output);
      for (ActionId consumer : file.staticConsumers) {
        hypothetical[consumer].insert(newActionId);
      }
      for (ActionId consumer : file.dynamicConsumers) {
        hypothetical[consumer].insert(newActionId);
      }
    }

    const std::vector<ActionId> cycle = findCycle(hypothetical);
    if (!cycle.empty()) {
      const std::string message =
          formatCycle(cycle, "adding action '" + declaration.name + "'",
                      newActionId, declaration.name);
      cleanup();
      throw DependencyCycleError(message, cycle);
    }

    ActionNode action;
    action.id = newActionId;
    action.name = declaration.name;
    action.staticInputs = std::move(inputIds);
    action.outputs = std::move(outputIds);

    nextActionId_++;
    actions_.emplace(newActionId, std::move(action));
    actionNames_.emplace(declaration.name, newActionId);

    ActionNode& inserted = actions_.at(newActionId);
    for (FileId input : inserted.staticInputs) {
      files_.at(input).staticConsumers.insert(newActionId);
    }
    for (FileId output : inserted.outputs) {
      files_.at(output).producer = newActionId;
    }

    recomputeActionDependencies(newActionId);
    for (FileId output : inserted.outputs) {
      const FileNode& file = files_.at(output);
      for (ActionId consumer : file.staticConsumers) {
        if (consumer != newActionId) {
          recomputeActionDependencies(consumer);
        }
      }
      for (ActionId consumer : file.dynamicConsumers) {
        if (consumer != newActionId) {
          recomputeActionDependencies(consumer);
        }
      }
    }

    return newActionId;
  }

  // Adds a dependency discovered while an action is executing.  The candidate
  // edge is rejected immediately (before mutation) if it closes a cycle.
  bool addDynamicDependency(ActionId actionId, FileId fileId) {
    ActionNode& action = actionNodeFor(actionId);
    FileNode& file = fileNodeFor(fileId);

    if (file.staticConsumers.find(actionId) != file.staticConsumers.end()) {
      return false;
    }
    if (file.dynamicConsumers.find(actionId) != file.dynamicConsumers.end()) {
      return false;
    }

    if (file.producer.has_value()) {
      const ActionId producer = *file.producer;
      if (producer == actionId) {
        throw DependencyCycleError(
            "dynamic dependency '" + file.path + "' of action '" +
                action.name + "' is produced by that same action",
            {producer, producer});
      }
      const std::vector<ActionId> producerPath = findPath(producer, actionId);
      if (!producerPath.empty()) {
        std::vector<ActionId> cycle = producerPath;
        cycle.push_back(producer);
        throw DependencyCycleError(
            formatCycle(cycle, "dynamic dependency '" + file.path +
                                   "' of action '" + action.name + "'"),
            cycle);
      }
    }

    action.dynamicInputs.push_back(fileId);
    file.dynamicConsumers.insert(actionId);
    recomputeActionDependencies(actionId);
    return true;
  }

  // Replaces the complete dynamic dependency set after a successful action.
  // Edges are validated as one transaction so a temporary intermediate graph
  // cannot be mistaken for a cycle.
  void replaceDynamicDependencies(ActionId actionId,
                                  const std::vector<FileId>& dependencies) {
    ActionNode& action = actionNodeFor(actionId);

    std::set<FileId> oldDynamic;
    for (FileId id : action.dynamicInputs) {
      oldDynamic.insert(id);
    }

    std::set<FileId> staticInputs;
    for (FileId id : action.staticInputs) {
      staticInputs.insert(id);
    }

    std::vector<FileId> newDynamic;
    std::set<FileId> seen;
    for (FileId id : dependencies) {
      if (staticInputs.find(id) != staticInputs.end()) {
        continue;
      }
      if (!seen.insert(id).second) {
        continue;
      }
      FileNode& file = fileNodeFor(id);
      if (file.producer.has_value() && *file.producer == actionId) {
        throw DependencyCycleError(
            "dynamic dependency '" + file.path + "' of action '" +
                action.name + "' is produced by that same action",
            {actionId, actionId});
      }
      newDynamic.push_back(id);
    }

    std::map<ActionId, std::set<ActionId>> hypothetical = actionDependencies_;
    hypothetical[actionId].clear();
    for (FileId id : action.staticInputs) {
      const auto producer = files_.at(id).producer;
      if (producer.has_value()) {
        hypothetical[actionId].insert(*producer);
      }
    }
    for (FileId id : newDynamic) {
      const auto producer = files_.at(id).producer;
      if (producer.has_value()) {
        hypothetical[actionId].insert(*producer);
      }
    }

      const std::vector<ActionId> cycle = findCycle(hypothetical);
    if (!cycle.empty()) {
      throw DependencyCycleError(
          formatCycle(cycle, "replacing dynamic dependencies of action '" +
                                 action.name + "'"),
          cycle);
    }

    for (FileId id : oldDynamic) {
      if (staticInputs.find(id) == staticInputs.end()) {
        files_.at(id).dynamicConsumers.erase(actionId);
      }
    }
    action.dynamicInputs = std::move(newDynamic);
    for (FileId id : action.dynamicInputs) {
      files_.at(id).dynamicConsumers.insert(actionId);
    }
    recomputeActionDependencies(actionId);
  }

  bool removeDynamicDependency(ActionId actionId, FileId fileId) {
    ActionNode& action = actionNodeFor(actionId);
    auto it = std::find(action.dynamicInputs.begin(),
                        action.dynamicInputs.end(), fileId);
    if (it == action.dynamicInputs.end()) {
      return false;
    }
    action.dynamicInputs.erase(it);
    if (fileNodeFor(fileId).staticConsumers.find(actionId) ==
        fileNodeFor(fileId).staticConsumers.end()) {
      fileNodeFor(fileId).dynamicConsumers.erase(actionId);
    }
    recomputeActionDependencies(actionId);
    return true;
  }

  void setFileDigest(FileId fileId, std::optional<Digest> digest) {
    fileNodeFor(fileId).contentDigest = std::move(digest);
  }

  void recordActionBuild(ActionId actionId,
                         std::map<FileId, Digest> inputDigests,
                         std::map<FileId, Digest> outputDigests) {
    ActionNode& action = actionNodeFor(actionId);
    action.inputDigests = std::move(inputDigests);
    action.outputDigests = std::move(outputDigests);
    action.built = true;
  }

  const FileNode& file(FileId id) const { return fileNodeFor(id); }
  const ActionNode& action(ActionId id) const { return actionNodeFor(id); }

  const std::unordered_map<FileId, FileNode>& files() const { return files_; }
  const std::unordered_map<ActionId, ActionNode>& actions() const {
    return actions_;
  }

  std::optional<FileId> findFile(std::string_view path) const {
    const auto it = pathToFile_.find(std::string(path));
    if (it == pathToFile_.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  std::optional<ActionId> findAction(std::string_view name) const {
    const auto it = actionNames_.find(std::string(name));
    if (it == actionNames_.end()) {
      return std::nullopt;
    }
    return it->second;
  }

  std::vector<FileId> actionInputs(ActionId actionId) const {
    const ActionNode& action = actionNodeFor(actionId);
    std::vector<FileId> result = action.staticInputs;
    result.insert(result.end(), action.dynamicInputs.begin(),
                  action.dynamicInputs.end());
    return uniqueIds(result);
  }

  const std::set<ActionId>& dependencies(ActionId actionId) const {
    static const std::set<ActionId> empty;
    const auto it = actionDependencies_.find(actionId);
    return it == actionDependencies_.end() ? empty : it->second;
  }

  const std::set<ActionId>& dependents(ActionId actionId) const {
    static const std::set<ActionId> empty;
    const auto it = actionDependents_.find(actionId);
    return it == actionDependents_.end() ? empty : it->second;
  }

private:
  static std::vector<FileId> uniqueIds(std::vector<FileId> ids) {
    std::vector<FileId> result;
    result.reserve(ids.size());
    std::set<FileId> seen;
    for (FileId id : ids) {
      if (seen.insert(id).second) {
        result.push_back(id);
      }
    }
    return result;
  }

  FileId ensureFile(const std::string& path, std::vector<FileId>* created) {
    const auto existing = pathToFile_.find(path);
    if (existing != pathToFile_.end()) {
      return existing->second;
    }

    FileNode node;
    node.id = nextFileId_++;
    node.path = path;
    const FileId id = node.id;
    files_.emplace(id, std::move(node));
    pathToFile_.emplace(path, id);
    if (created != nullptr) {
      created->push_back(id);
    }
    return id;
  }

  FileNode& fileNodeFor(FileId id) {
    const auto it = files_.find(id);
    if (it == files_.end()) {
      throw std::out_of_range("unknown file node " + std::to_string(id));
    }
    return it->second;
  }

  const FileNode& fileNodeFor(FileId id) const {
    const auto it = files_.find(id);
    if (it == files_.end()) {
      throw std::out_of_range("unknown file node " + std::to_string(id));
    }
    return it->second;
  }

  ActionNode& actionNodeFor(ActionId id) {
    const auto it = actions_.find(id);
    if (it == actions_.end()) {
      throw std::out_of_range("unknown action node " + std::to_string(id));
    }
    return it->second;
  }

  const ActionNode& actionNodeFor(ActionId id) const {
    const auto it = actions_.find(id);
    if (it == actions_.end()) {
      throw std::out_of_range("unknown action node " + std::to_string(id));
    }
    return it->second;
  }

  void recomputeActionDependencies(ActionId actionId) {
    const auto oldIt = actionDependencies_.find(actionId);
    if (oldIt != actionDependencies_.end()) {
      for (ActionId producer : oldIt->second) {
        actionDependents_[producer].erase(actionId);
      }
    }

    std::set<ActionId> dependencies;
    for (FileId input : actionInputs(actionId)) {
      const auto producer = files_.at(input).producer;
      if (producer.has_value()) {
        dependencies.insert(*producer);
      }
    }

    actionDependencies_[actionId] = dependencies;
    for (ActionId producer : dependencies) {
      actionDependents_[producer].insert(actionId);
    }
  }

  static std::vector<ActionId>
  findCycle(const std::map<ActionId, std::set<ActionId>>& graph) {
    std::map<ActionId, unsigned char> color;

    struct Frame {
      ActionId node;
      std::set<ActionId>::const_iterator next;
    };

    for (const auto& entry : graph) {
      if (color[entry.first] != 0) {
        continue;
      }

      std::vector<ActionId> path;
      std::vector<Frame> stack;
      color[entry.first] = 1;
      path.push_back(entry.first);
      stack.push_back({entry.first, graph.at(entry.first).begin()});

      while (!stack.empty()) {
        Frame& frame = stack.back();
        const auto end = graph.at(frame.node).end();
        if (frame.next == end) {
          color[frame.node] = 2;
          path.pop_back();
          stack.pop_back();
          continue;
        }

        const ActionId child = *frame.next;
        ++frame.next;
        const unsigned char childColor = color[child];
        if (childColor == 0) {
          color[child] = 1;
          path.push_back(child);
          stack.push_back({child, graph.at(child).begin()});
        } else if (childColor == 1) {
          const auto cycleStart = std::find(path.begin(), path.end(), child);
          std::vector<ActionId> cycle(cycleStart, path.end());
          cycle.push_back(child);
          return cycle;
        }
      }
    }
    return {};
  }

  std::vector<ActionId> findPath(ActionId from, ActionId to) const {
    if (from == to) {
      return {from};
    }

    std::deque<ActionId> queue;
    std::map<ActionId, ActionId> parent;
    std::map<ActionId, bool> visited;
    queue.push_back(from);
    visited[from] = true;

    while (!queue.empty()) {
      const ActionId current = queue.front();
      queue.pop_front();
      const auto dependencyIt = actionDependencies_.find(current);
      if (dependencyIt == actionDependencies_.end()) {
        continue;
      }
      for (ActionId next : dependencyIt->second) {
        if (visited[next]) {
          continue;
        }
        visited[next] = true;
        parent[next] = current;
        if (next == to) {
          std::vector<ActionId> path;
          ActionId cursor = to;
          while (true) {
            path.push_back(cursor);
            if (cursor == from) {
              break;
            }
            cursor = parent.at(cursor);
          }
          std::reverse(path.begin(), path.end());
          return path;
        }
        queue.push_back(next);
      }
    }
    return {};
  }

  std::string actionName(ActionId id) const {
    const auto it = actions_.find(id);
    if (it != actions_.end()) {
      return it->second.name;
    }
    return "action#" + std::to_string(id);
  }

  std::string formatCycle(const std::vector<ActionId>& cycle,
                          const std::string& context,
                          ActionId pendingAction = invalidNode,
                          std::string_view pendingName = {}) const {
    std::ostringstream stream;
    stream << "dependency cycle while " << context << ": ";
    for (std::size_t index = 0; index < cycle.size(); ++index) {
      if (index != 0) {
        stream << " -> ";
      }
      if (cycle[index] == pendingAction && !pendingName.empty()) {
        stream << pendingName;
      } else {
        stream << actionName(cycle[index]);
      }
    }
    return stream.str();
  }

  std::unordered_map<FileId, FileNode> files_;
  std::unordered_map<ActionId, ActionNode> actions_;
  std::unordered_map<std::string, FileId> pathToFile_;
  std::unordered_map<std::string, ActionId> actionNames_;

  std::map<ActionId, std::set<ActionId>> actionDependencies_;
  std::map<ActionId, std::set<ActionId>> actionDependents_;

  FileId nextFileId_ = 1;
  ActionId nextActionId_ = 1;
};

} // namespace ecbuild
