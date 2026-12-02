#pragma once

#include "ecbuild/depfile.hpp"
#include "ecbuild/digest.hpp"
#include "ecbuild/graph.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ecbuild {

class BuildEngine;
class ActionContext;

struct ActionSpec {
  std::string name;
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;

  // Optional GNU-make style depfiles produced by this action.  Prerequisites
  // become dynamic dependencies after a successful run.
  std::vector<std::string> depfiles;

  // The callback runs on a scheduler worker.  It may throw std::exception to
  // fail the build, or call ActionContext::addDependency() while it runs.
  std::function<void(ActionContext&)> run;
};

class ActionContext {
public:
  ActionContext(BuildEngine& engine, ActionId id, std::string name)
      : engine_(&engine), id_(id), name_(std::move(name)) {}

  ActionId id() const noexcept { return id_; }
  const std::string& name() const noexcept { return name_; }

  // Registers a dependency as soon as it is discovered.  The edge is checked
  // against the live graph and a DependencyCycleError is thrown immediately if
  // it closes a cycle.  The error is also retained so a callback cannot hide a
  // cycle by catching the exception.
  void addDependency(const std::string& path);
  void addDependencies(const std::vector<std::string>& paths);
  void addDepfile(const std::string& path);

  bool cycleDetected() const noexcept { return cycleDetected_; }
  const std::string& cycleMessage() const noexcept { return cycleMessage_; }

private:
  friend class BuildEngine;

  BuildEngine* engine_;
  ActionId id_;
  std::string name_;
  std::set<std::string> discoveredDependencies_;
  std::set<std::string> depfiles_;
  bool cycleDetected_ = false;
  std::string cycleMessage_;
};

struct BuildResult {
  bool success = true;
  bool cycleDetected = false;
  std::size_t actionsExecuted = 0;
  std::size_t actionsSkipped = 0;
  std::size_t earlyCutoffs = 0;

  std::vector<std::string> executedActions;
  std::vector<std::string> skippedActions;
  std::vector<std::string> unchangedOutputActions;
  std::string error;
};

// A long-lived, embeddable incremental build engine.  Calls to build() are
// serialized; graph construction must not race a build.  A single engine
// retains digest history between build() calls.
class BuildEngine {
public:
  explicit BuildEngine(std::size_t maxParallelActions = 0)
      : maxParallelActions_(maxParallelActions) {}

  ActionId addAction(ActionSpec spec) {
    if (spec.name.empty()) {
      throw std::invalid_argument("action name must not be empty");
    }

    DynamicDependencyGraph::ActionDeclaration declaration;
    declaration.name = spec.name;
    declaration.inputs = spec.inputs;
    declaration.outputs = spec.outputs;

    std::lock_guard<std::mutex> lock(graphMutex_);
    const ActionId id = graph_.addAction(declaration);
    specs_.emplace(id, std::move(spec));
    return id;
  }

  FileId addFile(const std::string& path) {
    std::lock_guard<std::mutex> lock(graphMutex_);
    return graph_.addFile(path);
  }

  std::optional<FileId> findFile(std::string_view path) const {
    std::lock_guard<std::mutex> lock(graphMutex_);
    return graph_.findFile(path);
  }

  std::optional<ActionId> findAction(std::string_view name) const {
    std::lock_guard<std::mutex> lock(graphMutex_);
    return graph_.findAction(name);
  }

  // Exposed for inspection and embedding.  The graph must not be mutated
  // concurrently with build(), except through ActionContext.
  const DynamicDependencyGraph& graph() const noexcept { return graph_; }

  BuildResult build();

private:
  friend class ActionContext;

  struct RuntimeState {
    bool candidate = false;
    enum class Status {
      Clean,
      Waiting,
      Ready,
      Running,
      Done,
      Skipped,
      Failed
    };
    Status status = Status::Clean;
    std::size_t pendingDependencies = 0;
    bool queued = false;
    bool didExecute = false;
    std::uint64_t startSequence = 0;
    std::uint64_t finishSequence = 0;
    std::set<FileId> inputsAtStart;
    std::set<ActionId> producersAtStart;
  };

  struct Completion {
    ActionId id = invalidNode;
    bool cycle = false;
    std::string error;
    std::set<std::string> discoveredDependencies;
    std::set<std::string> depfiles;
  };

  void addDiscoveredDependency(ActionId actionId, const std::string& path);

  static std::set<FileId> idSet(const std::vector<FileId>& ids) {
    return std::set<FileId>(ids.begin(), ids.end());
  }

  static std::size_t defaultParallelism() {
    const std::size_t hardware = std::thread::hardware_concurrency();
    return hardware == 0 ? 1 : hardware;
  }

  std::size_t effectiveParallelism(std::size_t candidateCount) const {
    std::size_t requested =
        maxParallelActions_ == 0 ? defaultParallelism() : maxParallelActions_;
    if (requested == 0) {
      requested = 1;
    }
    return std::min(requested, candidateCount);
  }

  static bool sameDigest(const std::optional<Digest>& current,
                         const std::map<FileId, Digest>& history,
                         FileId id) {
    if (!current.has_value()) {
      return false;
    }
    const auto it = history.find(id);
    return it != history.end() && it->second == *current;
  }

  DynamicDependencyGraph graph_;
  std::unordered_map<ActionId, ActionSpec> specs_;
  std::size_t maxParallelActions_ = 0;
  mutable std::mutex graphMutex_;
  std::mutex buildMutex_;
};

inline void ActionContext::addDependency(const std::string& path) {
  if (path.empty()) {
    throw std::invalid_argument("dynamic dependency path must not be empty");
  }
  try {
    engine_->addDiscoveredDependency(id_, path);
    discoveredDependencies_.insert(path);
  } catch (const DependencyCycleError& error) {
    cycleDetected_ = true;
    cycleMessage_ = error.what();
    throw;
  }
}

inline void ActionContext::addDependencies(
    const std::vector<std::string>& paths) {
  for (const std::string& path : paths) {
    addDependency(path);
  }
}

inline void ActionContext::addDepfile(const std::string& path) {
  if (path.empty()) {
    throw std::invalid_argument("depfile path must not be empty");
  }
  depfiles_.insert(path);
}

inline void BuildEngine::addDiscoveredDependency(ActionId actionId,
                                                 const std::string& path) {
  std::lock_guard<std::mutex> lock(graphMutex_);
  std::optional<FileId> fileId = graph_.findFile(path);
  if (!fileId.has_value()) {
    fileId = graph_.addFile(path);
  }
  graph_.addDynamicDependency(actionId, *fileId);
}

inline BuildResult BuildEngine::build() {
  std::lock_guard<std::mutex> buildLock(buildMutex_);
  BuildResult result;

  std::size_t candidateCount = 0;
  std::size_t terminalCount = 0;
  bool fatal = false;
  std::uint64_t nextSequence = 0;

  std::map<ActionId, RuntimeState> runtime;

  {
    std::lock_guard<std::mutex> lock(graphMutex_);

    // Observe the filesystem once at the start.  Missing generated outputs or
    // source inputs become nullptr digests and therefore force an evaluation.
    for (const auto& entry : graph_.files()) {
      std::string error;
      graph_.setFileDigest(entry.first, digestFile(entry.second.path, &error));
    }

    for (const auto& entry : graph_.actions()) {
      const ActionNode& action = entry.second;
      RuntimeState state;
      state.candidate = !action.built;

      if (!state.candidate) {
        for (FileId output : action.outputs) {
          if (!sameDigest(graph_.file(output).contentDigest,
                          action.outputDigests, output)) {
            state.candidate = true;
            break;
          }
        }
      }

      if (!state.candidate) {
        for (FileId input : graph_.actionInputs(action.id)) {
          if (!sameDigest(graph_.file(input).contentDigest, action.inputDigests,
                          input)) {
            state.candidate = true;
            break;
          }
        }
      }

      if (!state.candidate) {
        const std::set<FileId> currentInputs =
            idSet(graph_.actionInputs(action.id));
        if (currentInputs.size() != action.inputDigests.size()) {
          state.candidate = true;
        } else {
          for (FileId input : currentInputs) {
            if (action.inputDigests.find(input) == action.inputDigests.end()) {
              state.candidate = true;
              break;
            }
          }
        }
      }

      runtime.emplace(action.id, std::move(state));
    }

    // Candidate actions are a dirty closure: if an action may rewrite an
    // output, every consumer must at least be re-evaluated.  Re-evaluation can
    // still short-circuit if the rewritten output hash is unchanged.
    std::deque<ActionId> candidates;
    for (const auto& entry : runtime) {
      if (entry.second.candidate) {
        candidates.push_back(entry.first);
        ++candidateCount;
      }
    }
    while (!candidates.empty()) {
      const ActionId id = candidates.front();
      candidates.pop_front();
      const ActionNode& action = graph_.action(id);
      for (FileId output : action.outputs) {
        const FileNode& file = graph_.file(output);
        for (ActionId consumer : file.staticConsumers) {
          RuntimeState& child = runtime.at(consumer);
          if (!child.candidate) {
            child.candidate = true;
            ++candidateCount;
            candidates.push_back(consumer);
          }
        }
        for (ActionId consumer : file.dynamicConsumers) {
          RuntimeState& child = runtime.at(consumer);
          if (!child.candidate) {
            child.candidate = true;
            ++candidateCount;
            candidates.push_back(consumer);
          }
        }
      }
    }

    for (auto& entry : runtime) {
      RuntimeState& state = entry.second;
      if (!state.candidate) {
        state.status = RuntimeState::Status::Clean;
        continue;
      }
      state.status = RuntimeState::Status::Waiting;
      for (ActionId producer : graph_.dependencies(entry.first)) {
        if (runtime.at(producer).candidate) {
          ++state.pendingDependencies;
        }
      }
    }
  }

  std::deque<ActionId> ready;
  for (auto& entry : runtime) {
    if (entry.second.candidate &&
        entry.second.pendingDependencies == 0) {
      entry.second.status = RuntimeState::Status::Ready;
      entry.second.queued = true;
      ready.push_back(entry.first);
    }
  }

  if (candidateCount == 0) {
    return result;
  }

  struct Task {
    ActionId id = invalidNode;
    ActionSpec spec;
  };

  std::mutex poolMutex;
  std::condition_variable workAvailable;
  std::condition_variable completionAvailable;
  std::deque<Task> tasks;
  std::deque<Completion> completions;
  bool shuttingDown = false;

  auto worker = [&]() {
    while (true) {
      Task task;
      {
        std::unique_lock<std::mutex> lock(poolMutex);
        workAvailable.wait(lock, [&]() {
          return shuttingDown || !tasks.empty();
        });
        if (tasks.empty()) {
          if (shuttingDown) {
            return;
          }
          continue;
        }
        task = std::move(tasks.front());
        tasks.pop_front();
      }

      Completion completion;
      completion.id = task.id;
      ActionContext context(*this, task.id, task.spec.name);
      try {
        if (task.spec.run) {
          task.spec.run(context);
        }
      } catch (const DependencyCycleError& error) {
        completion.cycle = true;
        completion.error = error.what();
      } catch (const std::exception& error) {
        completion.error = error.what();
      } catch (...) {
        completion.error = "action threw an unknown exception";
      }

      if (context.cycleDetected()) {
        completion.cycle = true;
        if (completion.error.empty()) {
          completion.error = context.cycleMessage();
        }
      }
      completion.discoveredDependencies =
          std::move(context.discoveredDependencies_);
      completion.depfiles = std::move(context.depfiles_);

      {
        std::lock_guard<std::mutex> lock(poolMutex);
        completions.push_back(std::move(completion));
      }
      completionAvailable.notify_one();
    }
  };

  const std::size_t workerCount = effectiveParallelism(candidateCount);
  std::vector<std::thread> workers;
  workers.reserve(workerCount);
  for (std::size_t index = 0; index < workerCount; ++index) {
    workers.emplace_back(worker);
  }

  auto enqueueReady = [&](ActionId id) {
    RuntimeState& state = runtime.at(id);
    if (state.queued) {
      return;
    }
    state.queued = true;
    state.status = RuntimeState::Status::Ready;
    ready.push_back(id);
  };

  auto finishAction = [&](ActionId id, RuntimeState::Status status) {
    RuntimeState& state = runtime.at(id);
    state.status = status;
    state.finishSequence = ++nextSequence;
    ++terminalCount;

    std::vector<ActionId> dependents;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      const std::set<ActionId>& graphDependents = graph_.dependents(id);
      dependents.assign(graphDependents.begin(), graphDependents.end());
    }

    for (ActionId dependent : dependents) {
      RuntimeState& child = runtime.at(dependent);
      if (!child.candidate ||
          child.status != RuntimeState::Status::Waiting ||
          child.pendingDependencies == 0) {
        continue;
      }
      --child.pendingDependencies;
      if (child.pendingDependencies == 0) {
        enqueueReady(dependent);
      }
    }
  };

  auto shouldSkip = [&](ActionId id) {
    std::lock_guard<std::mutex> lock(graphMutex_);
    const ActionNode& action = graph_.action(id);
    if (!action.built) {
      return false;
    }

    const std::vector<FileId> inputs = graph_.actionInputs(id);
    const std::set<FileId> currentInputs = idSet(inputs);
    if (currentInputs.size() != action.inputDigests.size()) {
      return false;
    }
    for (FileId input : inputs) {
      const auto previous = action.inputDigests.find(input);
      if (previous == action.inputDigests.end() ||
          !graph_.file(input).contentDigest.has_value() ||
          previous->second != *graph_.file(input).contentDigest) {
        return false;
      }
    }

    if (action.outputs.size() != action.outputDigests.size()) {
      return false;
    }
    for (FileId output : action.outputs) {
      const auto previous = action.outputDigests.find(output);
      if (previous == action.outputDigests.end() ||
          !graph_.file(output).contentDigest.has_value() ||
          previous->second != *graph_.file(output).contentDigest) {
        return false;
      }
    }
    return true;
  };

  auto dispatch = [&](ActionId id) {
    RuntimeState& state = runtime.at(id);
    state.status = RuntimeState::Status::Running;
    state.queued = false;
    state.didExecute = true;
    state.startSequence = ++nextSequence;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      state.inputsAtStart = idSet(graph_.actionInputs(id));
      state.producersAtStart.clear();
      for (ActionId producer : graph_.dependencies(id)) {
        state.producersAtStart.insert(producer);
      }
    }

    ActionSpec spec = specs_.at(id);
    {
      std::lock_guard<std::mutex> lock(poolMutex);
      tasks.push_back({id, std::move(spec)});
    }
    workAvailable.notify_one();
  };

  auto processCompletion = [&](Completion completion) {
    RuntimeState& state = runtime.at(completion.id);
    std::string actionName;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      actionName = graph_.action(completion.id).name;
    }
    ++result.actionsExecuted;
    result.executedActions.push_back(actionName);

    if (completion.cycle) {
      fatal = true;
      result.success = false;
      result.cycleDetected = true;
      result.error = completion.error.empty()
                         ? "dynamic dependency cycle detected"
                         : completion.error;
      state.status = RuntimeState::Status::Failed;
      return;
    }
    if (!completion.error.empty()) {
      fatal = true;
      result.success = false;
      result.error = "action '" + actionName + "' failed: " + completion.error;
      state.status = RuntimeState::Status::Failed;
      return;
    }

    std::set<std::string> dependencyPaths =
        std::move(completion.discoveredDependencies);

    std::set<std::string> depfilePaths = completion.depfiles;
    // Configured depfiles are immutable for the duration of a build.
    auto specIt = specs_.find(completion.id);
    if (specIt != specs_.end()) {
      for (const std::string& depfile : specIt->second.depfiles) {
        depfilePaths.insert(depfile);
      }
    }

    for (const std::string& depfile : depfilePaths) {
      std::ifstream input(depfile, std::ios::binary);
      if (!input) {
        continue;
      }
      std::string contents((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
      if (!input.eof() && input.fail()) {
        fatal = true;
        result.success = false;
        result.error = "cannot read depfile '" + depfile + "'";
        state.status = RuntimeState::Status::Failed;
        return;
      }
      const Depfile parsed = parseMakeDepfile(contents);
      for (const std::string& prerequisite : parsed.prerequisites) {
        dependencyPaths.insert(prerequisite);
      }
    }

    std::vector<FileId> dynamicIds;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      for (const std::string& path : dependencyPaths) {
        std::optional<FileId> fileId = graph_.findFile(path);
        if (!fileId.has_value()) {
          fileId = graph_.addFile(path);
        }
        try {
          graph_.addDynamicDependency(completion.id, *fileId);
        } catch (const DependencyCycleError& error) {
          fatal = true;
          result.success = false;
          result.cycleDetected = true;
          result.error = error.what();
          state.status = RuntimeState::Status::Failed;
          return;
        }
        dynamicIds.push_back(*fileId);
      }
      try {
        graph_.replaceDynamicDependencies(completion.id, dynamicIds);
      } catch (const DependencyCycleError& error) {
        fatal = true;
        result.success = false;
        result.cycleDetected = true;
        result.error = error.what();
        state.status = RuntimeState::Status::Failed;
        return;
      }
    }

    // A dependency on a generated file that was not known before the action
    // started can invalidate the action's output.  If its producer ran after
    // this action started, wait for it and execute this action again.
    bool lateWait = false;
    std::set<ActionId> unsafeProducers;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      const std::vector<FileId> currentInputs =
          graph_.actionInputs(completion.id);
      for (FileId input : currentInputs) {
        if (state.inputsAtStart.find(input) != state.inputsAtStart.end()) {
          continue;
        }
        const auto producer = graph_.file(input).producer;
        if (!producer.has_value() ||
            *producer == completion.id ||
            state.producersAtStart.find(*producer) !=
                state.producersAtStart.end()) {
          continue;
        }
        unsafeProducers.insert(*producer);
      }
    }

    for (ActionId producer : unsafeProducers) {
      RuntimeState& producerState = runtime.at(producer);
      const bool executedAfterStart =
          producerState.didExecute &&
          producerState.finishSequence > state.startSequence;
      const bool stillActive =
          producerState.status == RuntimeState::Status::Waiting ||
          producerState.status == RuntimeState::Status::Ready ||
          producerState.status == RuntimeState::Status::Running;
      if (executedAfterStart || stillActive) {
        lateWait = true;
        if (!executedAfterStart) {
          ++state.pendingDependencies;
        }
      }
    }

    if (lateWait) {
      state.status = RuntimeState::Status::Waiting;
      if (state.pendingDependencies == 0) {
        enqueueReady(completion.id);
      }
      return;
    }

    std::map<FileId, Digest> previousOutputs;
    bool builtBefore = false;
    std::vector<FileId> inputIds;
    std::vector<FileId> outputIds;
    std::vector<std::pair<FileId, std::string>> inputPaths;
    std::vector<std::pair<FileId, std::string>> outputPaths;
    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      const ActionNode& action = graph_.action(completion.id);
      previousOutputs = action.outputDigests;
      builtBefore = action.built;
      inputIds = graph_.actionInputs(completion.id);
      outputIds = action.outputs;
      inputPaths.reserve(inputIds.size());
      for (FileId input : inputIds) {
        inputPaths.emplace_back(input, graph_.file(input).path);
      }
      outputPaths.reserve(outputIds.size());
      for (FileId output : outputIds) {
        outputPaths.emplace_back(output, graph_.file(output).path);
      }
    }

    std::map<FileId, Digest> currentInputs;
    std::map<FileId, Digest> outputDigests;
    for (const auto& entry : inputPaths) {
      std::string error;
      const auto digest = digestFile(entry.second, &error);
      if (digest.has_value()) {
        currentInputs.emplace(entry.first, *digest);
      }
    }

    for (const auto& entry : outputPaths) {
      std::string error;
      const auto digest = digestFile(entry.second, &error);
      if (!digest.has_value()) {
        fatal = true;
        result.success = false;
        result.error = "action '" + actionName +
                       "' completed without producing output '" +
                       entry.second + "'";
        state.status = RuntimeState::Status::Failed;
        return;
      }
      outputDigests.emplace(entry.first, *digest);
    }

    bool unchanged = builtBefore;
    for (FileId output : outputIds) {
      const auto previous = previousOutputs.find(output);
      const auto current = outputDigests.find(output);
      if (previous == previousOutputs.end() ||
          current == outputDigests.end() || previous->second != current->second) {
        unchanged = false;
        break;
      }
    }

    {
      std::lock_guard<std::mutex> lock(graphMutex_);
      for (const auto& entry : currentInputs) {
        graph_.setFileDigest(entry.first, entry.second);
      }
      for (const auto& entry : outputDigests) {
        graph_.setFileDigest(entry.first, entry.second);
      }
      graph_.recordActionBuild(completion.id, std::move(currentInputs),
                               std::move(outputDigests));
    }

    if (unchanged) {
      result.unchangedOutputActions.push_back(actionName);
    }
    finishAction(completion.id, RuntimeState::Status::Done);
  };

  std::size_t running = 0;
  while (!fatal && terminalCount < candidateCount) {
    while (!fatal && running < workerCount && !ready.empty()) {
      const ActionId id = ready.front();
      ready.pop_front();
      RuntimeState& state = runtime.at(id);
      state.queued = false;

      if (shouldSkip(id)) {
        state.status = RuntimeState::Status::Skipped;
        ++result.actionsSkipped;
        ++result.earlyCutoffs;
        {
          std::lock_guard<std::mutex> lock(graphMutex_);
          result.skippedActions.push_back(graph_.action(id).name);
        }
        finishAction(id, RuntimeState::Status::Skipped);
        continue;
      }

      dispatch(id);
      ++running;
    }

    if (fatal || terminalCount >= candidateCount) {
      break;
    }
    if (running == 0) {
      if (ready.empty()) {
        fatal = true;
        result.success = false;
        result.error = "scheduler stalled with unresolved actions";
      }
      continue;
    }

    Completion completion;
    {
      std::unique_lock<std::mutex> lock(poolMutex);
      completionAvailable.wait(lock, [&]() { return !completions.empty(); });
      completion = std::move(completions.front());
      completions.pop_front();
    }
    --running;
    processCompletion(std::move(completion));
  }

  {
    std::lock_guard<std::mutex> lock(poolMutex);
    if (fatal) {
      tasks.clear();
    }
    shuttingDown = true;
  }
  workAvailable.notify_all();
  for (std::thread& thread : workers) {
    if (thread.joinable()) {
      thread.join();
    }
  }

  return result;
}

} // namespace ecbuild
