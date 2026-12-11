#include "engine_internal.hpp"
#include "partition.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

namespace gsb {

namespace {

struct CandidateCode {
  std::vector<ColorId> colors;
  std::vector<std::uint64_t> edges;
};

bool codeLess(const CandidateCode& left, const CandidateCode& right) {
  if (left.colors != right.colors) return left.colors < right.colors;
  return left.edges < right.edges;
}

struct SearchFrame {
  RefinedPartition partition;
  std::vector<VertexId> candidates;
  std::size_t nextCandidate = 0;
  bool candidatesReady = false;
};

class GeneralCanonicalSearch {
public:
  GeneralCanonicalSearch(const Graph& graph, const SolveOptions& options)
      : graph_(graph), options_(options) {}

  void run(RefinedPartition root) {
    root.refineStable(graph_);
    ++nodes_;
    if (options_.searchNodeLimit != 0 &&
        nodes_ > options_.searchNodeLimit) {
      aborted_ = true;
      return;
    }

    std::vector<SearchFrame> stack;
    stack.reserve(64);
    SearchFrame rootFrame;
    rootFrame.partition = std::move(root);
    stack.push_back(std::move(rootFrame));

    while (!stack.empty() && !aborted_) {
      SearchFrame& frame = stack.back();

      if (!frame.candidatesReady) {
        if (frame.partition.classCount() == frame.partition.vertexCount) {
          recordLeaf(frame.partition);
          stack.pop_back();
          continue;
        }
        std::uint32_t cell = frame.partition.selectTargetCell();
        if (cell == UINT32_MAX) {
          recordLeaf(frame.partition);
          stack.pop_back();
          continue;
        }
        frame.candidates.reserve(frame.partition.classSize[cell]);
        std::uint32_t begin = frame.partition.classStart[cell];
        for (std::uint32_t i = 0; i < frame.partition.classSize[cell]; ++i) {
          frame.candidates.push_back(frame.partition.order[begin + i]);
        }
        frame.candidatesReady = true;
      }

      if (frame.nextCandidate >= frame.candidates.size()) {
        stack.pop_back();
        continue;
      }

      VertexId candidate = frame.candidates[frame.nextCandidate++];
      RefinedPartition child = frame.partition.individualize(candidate);
      child.refineStable(graph_);
      ++nodes_;
      if (options_.searchNodeLimit != 0 &&
          nodes_ > options_.searchNodeLimit) {
        aborted_ = true;
        break;
      }

      SearchFrame childFrame;
      childFrame.partition = std::move(child);
      stack.push_back(std::move(childFrame));
    }
  }

  bool hasBest() const { return hasBest_; }
  const std::vector<VertexId>& bestOrder() const { return bestOrder_; }
  std::uint64_t nodes() const { return nodes_; }
  std::uint64_t leaves() const { return leaves_; }
  bool aborted() const { return aborted_; }

private:
  const Graph& graph_;
  const SolveOptions& options_;
  CandidateCode bestCode_;
  std::vector<VertexId> bestOrder_;
  bool hasBest_ = false;
  bool aborted_ = false;
  std::uint64_t nodes_ = 0;
  std::uint64_t leaves_ = 0;

  CandidateCode makeCode(const RefinedPartition& partition) const {
    CandidateCode code;
    const std::uint32_t n = graph_.vertexCount();
    code.colors.resize(n);
    code.edges.reserve(graph_.edges().size());
    for (std::uint32_t position = 0; position < n; ++position) {
      code.colors[position] = graph_.colors()[partition.order[position]];
    }
    for (const Edge& edge : graph_.edges()) {
      code.edges.push_back(packCanonicalEdge(
          partition.position[edge.first],
          partition.position[edge.second]));
    }
    std::sort(code.edges.begin(), code.edges.end());
    return code;
  }

  void recordLeaf(const RefinedPartition& partition) {
    CandidateCode code = makeCode(partition);
    ++leaves_;
    if (!hasBest_ || codeLess(code, bestCode_)) {
      hasBest_ = true;
      bestCode_ = std::move(code);
      bestOrder_ = partition.order;
    }
  }
};

}  // namespace

CanonicalResult solveGeneral(const Graph& graph,
                             const SolveOptions& options) {
  const auto started = std::chrono::steady_clock::now();
  std::vector<std::uint32_t> baseClasses = structuralBaseClasses(graph);
  RefinedPartition root =
      RefinedPartition::initialClasses(graph, baseClasses);
  GeneralCanonicalSearch search(graph, options);
  search.run(std::move(root));
  if (search.aborted() || !search.hasBest()) {
    CanonicalResult failure;
    failure.error = "general canonical search did not complete";
    return failure;
  }

  BigUint automorphismOrder = countGeneralAutomorphisms(graph, options);
  double elapsed =
      std::chrono::duration<double>(
          std::chrono::steady_clock::now() - started)
          .count();
  return finishCanonicalResult(
      graph, search.bestOrder(), std::move(automorphismOrder),
      search.nodes(), search.leaves(), elapsed);
}

}  // namespace gsb
