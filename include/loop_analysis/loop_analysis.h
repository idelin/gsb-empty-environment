// Natural loop forest and exit-structure analysis for arbitrary CFGs.
//
// Pipeline:
//   1. Prune unreachable blocks (DFS from the entry block).
//   2. Compute immediate dominators (Cooper-Harvey-Kennedy).
//   3. Find back edges: B -> H where H dominates B.
//   4. Merge back edges sharing a header into one natural loop body.
//   5. Build the loop nest tree by strict containment.
//   6. Derive preheader, latches, exiting/exit blocks, dedicated exits.
//   7. Detect irreducible multi-entry regions via Tarjan SCC.
//
// Zero external dependencies; C++17, header-only.

#pragma once

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace loopana {

class CFG {
public:
  int addBlock() {
    succ_.emplace_back();
    pred_.emplace_back();
    return static_cast<int>(succ_.size()) - 1;
  }

  void addEdge(int from, int to) {
    succ_[from].push_back(to);
    pred_[to].push_back(from);
  }

  void setEntry(int entry) { entry_ = entry; }
  int entry() const { return entry_; }
  int numBlocks() const { return static_cast<int>(succ_.size()); }
  const std::vector<int> &succ(int b) const { return succ_[b]; }
  const std::vector<int> &pred(int b) const { return pred_[b]; }

private:
  int entry_ = 0;
  std::vector<std::vector<int>> succ_;
  std::vector<std::vector<int>> pred_;
};

struct Loop {
  int id = -1;
  int header = -1;
  std::vector<int> blocks;        // sorted, unique, includes header
  std::vector<int> latches;       // back-edge sources, sorted
  std::vector<int> exitingBlocks; // in-loop blocks with a successor outside
  std::vector<int> exitBlocks;    // out-of-loop successors of exiting blocks
  int preheader = -1;             // -1 when no single preheader exists
  bool dedicatedExits = false;
  Loop *parent = nullptr;
  std::vector<Loop *> children;

  bool contains(int b) const {
    return std::binary_search(blocks.begin(), blocks.end(), b);
  }
  int depth() const {
    int d = 1;
    for (Loop *p = parent; p; p = p->parent)
      ++d;
    return d;
  }
};

struct IrreducibleRegion {
  int id = -1;
  std::vector<int> blocks;      // SCC members, sorted
  std::vector<int> entryBlocks; // members with a reachable predecessor outside
};

class LoopAnalysis {
public:
  explicit LoopAnalysis(const CFG &cfg) : cfg_(cfg) { run(); }

  const CFG &cfg() const { return cfg_; }

  bool isReachable(int b) const { return reachable_[b]; }
  const std::vector<int> &unreachableBlocks() const { return unreachable_; }

  // Immediate dominator of b, or -1 (entry block / unreachable block).
  int idom(int b) const { return idom_[b]; }

  bool dominates(int a, int b) const {
    if (!reachable_[a] || !reachable_[b])
      return false;
    for (int cur = b;; cur = idom_[cur]) {
      if (cur == a)
        return true;
      if (idom_[cur] == cur || idom_[cur] == -1)
        return false;
    }
  }

  const std::vector<std::pair<int, int>> &backEdges() const {
    return backEdges_;
  }

  const std::vector<std::unique_ptr<Loop>> &loops() const { return loops_; }
  const std::vector<Loop *> &topLevelLoops() const { return topLevel_; }

  // Innermost natural loop containing b, or nullptr.
  const Loop *loopFor(int b) const { return loopFor_[b]; }

  const std::vector<IrreducibleRegion> &irreducibleRegions() const {
    return irreducible_;
  }
  bool inIrreducibleRegion(int b) const { return irreducibleOf_[b] != -1; }
  int irreducibleRegionOf(int b) const { return irreducibleOf_[b]; }

private:
  const CFG &cfg_;
  std::vector<char> reachable_;
  std::vector<int> unreachable_;
  std::vector<int> idom_;
  std::vector<std::pair<int, int>> backEdges_; // (latch, header)
  std::vector<std::unique_ptr<Loop>> loops_;
  std::vector<Loop *> topLevel_;
  std::vector<Loop *> loopFor_;
  std::vector<IrreducibleRegion> irreducible_;
  std::vector<int> irreducibleOf_;

  void run() {
    const int n = cfg_.numBlocks();
    reachable_.assign(n, 0);
    idom_.assign(n, -1);
    loopFor_.assign(n, nullptr);
    irreducibleOf_.assign(n, -1);

    computeReachability();
    computeDominators();
    findBackEdges();
    buildLoops();
    buildNestTree();
    computeLoopDetails();
    findIrreducibleRegions();
  }

  void computeReachability() {
    if (cfg_.numBlocks() == 0)
      return;
    std::vector<int> stack{cfg_.entry()};
    reachable_[cfg_.entry()] = 1;
    while (!stack.empty()) {
      int b = stack.back();
      stack.pop_back();
      for (int s : cfg_.succ(b))
        if (!reachable_[s]) {
          reachable_[s] = 1;
          stack.push_back(s);
        }
    }
    for (int b = 0; b < cfg_.numBlocks(); ++b)
      if (!reachable_[b])
        unreachable_.push_back(b);
  }

  // Cooper-Harvey-Kennedy iterative dominator algorithm over the
  // reachable subgraph, using reverse postorder numbering.
  void computeDominators() {
    if (cfg_.numBlocks() == 0)
      return;
    const int entry = cfg_.entry();

    // Postorder via iterative DFS, then reverse for RPO.
    std::vector<int> rpo;
    std::vector<char> visited(cfg_.numBlocks(), 0);
    std::vector<std::pair<int, size_t>> stack;
    stack.emplace_back(entry, 0);
    visited[entry] = 1;
    std::vector<int> postorder;
    while (!stack.empty()) {
      auto &top = stack.back();
      int b = top.first;
      if (top.second < cfg_.succ(b).size()) {
        int s = cfg_.succ(b)[top.second++];
        if (!visited[s]) {
          visited[s] = 1;
          stack.emplace_back(s, 0);
        }
      } else {
        postorder.push_back(b);
        stack.pop_back();
      }
    }
    rpo.assign(postorder.rbegin(), postorder.rend());

    std::vector<int> rpoNum(cfg_.numBlocks(), -1);
    for (int i = 0; i < static_cast<int>(rpo.size()); ++i)
      rpoNum[rpo[i]] = i;

    auto intersect = [&](int a, int b) {
      while (a != b) {
        while (rpoNum[a] > rpoNum[b])
          a = idom_[a];
        while (rpoNum[b] > rpoNum[a])
          b = idom_[b];
      }
      return a;
    };

    idom_[entry] = entry;
    bool changed = true;
    while (changed) {
      changed = false;
      for (int b : rpo) {
        if (b == entry)
          continue;
        int newIdom = -1;
        for (int p : cfg_.pred(b)) {
          if (!reachable_[p] || idom_[p] == -1)
            continue;
          newIdom = (newIdom == -1) ? p : intersect(p, newIdom);
        }
        if (newIdom != -1 && idom_[b] != newIdom) {
          idom_[b] = newIdom;
          changed = true;
        }
      }
    }
    idom_[entry] = -1; // entry has no immediate dominator
  }

  void findBackEdges() {
    for (int b = 0; b < cfg_.numBlocks(); ++b) {
      if (!reachable_[b])
        continue;
      for (int s : cfg_.succ(b))
        if (reachable_[s] && dominates(s, b))
          backEdges_.emplace_back(b, s);
    }
    std::sort(backEdges_.begin(), backEdges_.end());
  }

  // Natural loop body of back edge (latch -> header): header plus every
  // block that can reach the latch without passing through the header.
  static void collectLoopBody(const CFG &cfg,
                              const std::vector<char> &reachable, int latch,
                              int header, std::vector<char> &inLoop) {
    std::vector<int> stack;
    inLoop[header] = 1;
    if (!inLoop[latch]) {
      inLoop[latch] = 1;
      stack.push_back(latch);
    }
    while (!stack.empty()) {
      int b = stack.back();
      stack.pop_back();
      for (int p : cfg.pred(b))
        if (reachable[p] && !inLoop[p]) {
          inLoop[p] = 1;
          stack.push_back(p);
        }
    }
  }

  void buildLoops() {
    // Group back edges by header so multiple latches merge into one loop.
    std::unordered_map<int, std::vector<int>> latchesByHeader;
    for (auto &be : backEdges_)
      latchesByHeader[be.second].push_back(be.first);

    std::vector<char> inLoop(cfg_.numBlocks(), 0);
    for (auto &kv : latchesByHeader) {
      const int header = kv.first;
      std::fill(inLoop.begin(), inLoop.end(), 0);
      for (int latch : kv.second)
        collectLoopBody(cfg_, reachable_, latch, header, inLoop);

      auto loop = std::make_unique<Loop>();
      loop->id = static_cast<int>(loops_.size());
      loop->header = header;
      for (int b = 0; b < cfg_.numBlocks(); ++b)
        if (inLoop[b])
          loop->blocks.push_back(b);
      loop->latches = kv.second;
      std::sort(loop->latches.begin(), loop->latches.end());
      loop->latches.erase(
          std::unique(loop->latches.begin(), loop->latches.end()),
          loop->latches.end());
      loops_.push_back(std::move(loop));
    }

    // Innermost loop per block (smallest loop containing the block).
    std::vector<Loop *> bySize;
    for (auto &l : loops_)
      bySize.push_back(l.get());
    std::sort(bySize.begin(), bySize.end(),
              [](const Loop *a, const Loop *b) {
                return a->blocks.size() < b->blocks.size();
              });
    for (Loop *l : bySize)
      for (int b : l->blocks)
        if (!loopFor_[b])
          loopFor_[b] = l;
  }

  void buildNestTree() {
    // Natural loops with distinct headers are disjoint or strictly nested,
    // so the parent of L is the smallest loop containing L's header.
    std::vector<Loop *> bySize;
    for (auto &l : loops_)
      bySize.push_back(l.get());
    std::sort(bySize.begin(), bySize.end(),
              [](const Loop *a, const Loop *b) {
                return a->blocks.size() < b->blocks.size();
              });
    for (size_t i = 0; i < bySize.size(); ++i) {
      Loop *inner = bySize[i];
      for (size_t j = i + 1; j < bySize.size(); ++j) {
        if (bySize[j]->contains(inner->header)) {
          inner->parent = bySize[j];
          bySize[j]->children.push_back(inner);
          break;
        }
      }
      if (!inner->parent)
        topLevel_.push_back(inner);
    }
    for (auto &l : loops_)
      std::sort(l->children.begin(), l->children.end(),
                [](const Loop *a, const Loop *b) { return a->id < b->id; });
    std::sort(topLevel_.begin(), topLevel_.end(),
              [](const Loop *a, const Loop *b) { return a->id < b->id; });
  }

  void computeLoopDetails() {
    for (auto &loopPtr : loops_) {
      Loop &loop = *loopPtr;

      // Exiting / exit blocks.
      std::vector<char> seenExit(cfg_.numBlocks(), 0);
      for (int b : loop.blocks)
        for (int s : cfg_.succ(b))
          if (reachable_[s] && !loop.contains(s)) {
            loop.exitingBlocks.push_back(b);
            if (!seenExit[s]) {
              seenExit[s] = 1;
              loop.exitBlocks.push_back(s);
            }
          }
      std::sort(loop.exitingBlocks.begin(), loop.exitingBlocks.end());
      std::sort(loop.exitBlocks.begin(), loop.exitBlocks.end());

      // Dedicated exits: no exit block is reachable from outside the loop.
      loop.dedicatedExits = true;
      for (int x : loop.exitBlocks)
        for (int p : cfg_.pred(x))
          if (reachable_[p] && !loop.contains(p))
            loop.dedicatedExits = false;

      // Preheader: unique reachable predecessor of the header outside the
      // loop, and that predecessor's only successor is the header.
      int preheader = -1;
      int outsidePreds = 0;
      for (int p : cfg_.pred(loop.header))
        if (reachable_[p] && !loop.contains(p)) {
          ++outsidePreds;
          preheader = p;
        }
      if (outsidePreds == 1 && cfg_.succ(preheader).size() == 1)
        loop.preheader = preheader;
    }
  }

  // Tarjan SCC over the reachable subgraph. A cyclic SCC is reducible iff
  // some member dominates every member (its natural-loop header); otherwise
  // it is an irreducible multi-entry region.
  void findIrreducibleRegions() {
    const int n = cfg_.numBlocks();
    std::vector<int> index(n, -1), lowlink(n, 0), onStack(n, 0);
    std::vector<int> stack;
    int nextIndex = 0;

    // Iterative Tarjan to avoid recursion depth limits.
    std::vector<std::pair<int, size_t>> callStack;
    for (int root = 0; root < n; ++root) {
      if (!reachable_[root] || index[root] != -1)
        continue;
      callStack.emplace_back(root, 0);
      index[root] = lowlink[root] = nextIndex++;
      stack.push_back(root);
      onStack[root] = 1;
      while (!callStack.empty()) {
        auto &frame = callStack.back();
        int v = frame.first;
        if (frame.second < cfg_.succ(v).size()) {
          int w = cfg_.succ(v)[frame.second++];
          if (!reachable_[w])
            continue;
          if (index[w] == -1) {
            index[w] = lowlink[w] = nextIndex++;
            stack.push_back(w);
            onStack[w] = 1;
            callStack.emplace_back(w, 0);
          } else if (onStack[w]) {
            lowlink[v] = std::min(lowlink[v], index[w]);
          }
        } else {
          callStack.pop_back();
          if (!callStack.empty())
            lowlink[callStack.back().first] =
                std::min(lowlink[callStack.back().first], lowlink[v]);
          if (lowlink[v] == index[v]) {
            std::vector<int> scc;
            while (true) {
              int w = stack.back();
              stack.pop_back();
              onStack[w] = 0;
              scc.push_back(w);
              if (w == v)
                break;
            }
            classifySCC(scc);
          }
        }
      }
    }
  }

  void classifySCC(std::vector<int> &scc) {
    bool cyclic = scc.size() > 1;
    if (scc.size() == 1) {
      int b = scc[0];
      const auto &succs = cfg_.succ(b);
      cyclic = std::find(succs.begin(), succs.end(), b) != succs.end();
    }
    if (!cyclic)
      return;

    bool reducible = false;
    for (int h : scc) {
      bool dominatesAll = true;
      for (int b : scc)
        if (!dominates(h, b)) {
          dominatesAll = false;
          break;
        }
      if (dominatesAll) {
        reducible = true;
        break;
      }
    }
    if (reducible)
      return;

    std::sort(scc.begin(), scc.end());
    std::vector<char> inSCC(cfg_.numBlocks(), 0);
    for (int b : scc)
      inSCC[b] = 1;

    IrreducibleRegion region;
    region.id = static_cast<int>(irreducible_.size());
    region.blocks = scc;
    for (int b : scc)
      for (int p : cfg_.pred(b))
        if (reachable_[p] && !inSCC[p]) {
          region.entryBlocks.push_back(b);
          break;
        }
    std::sort(region.entryBlocks.begin(), region.entryBlocks.end());
    for (int b : scc)
      irreducibleOf_[b] = region.id;
    irreducible_.push_back(std::move(region));
  }
};

} // namespace loopana
