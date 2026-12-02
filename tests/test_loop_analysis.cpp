// Structural tests for loopana::LoopAnalysis. Zero external deps; plain
// assert-style checks driven by a tiny CHECK macro.

#include "loop_analysis/loop_analysis.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
    }                                                                        \
  } while (0)

static bool eq(const std::vector<int> &a, std::vector<int> b) {
  return a == b;
}

using loopana::CFG;
using loopana::LoopAnalysis;
using loopana::Loop;

// Graph A: nested loops; the inner loop has two latches sharing header 2.
//
//   0 -> 1
//   1 -> 2, 6        (outer header; exit to 6)
//   2 -> 3, 4, 5     (inner header; exit to 5)
//   3 -> 2           (inner latch)
//   4 -> 2           (inner latch, shared header)
//   5 -> 1           (outer latch)
static void testNestedSharedHeader() {
  CFG cfg;
  for (int i = 0; i < 7; ++i)
    cfg.addBlock();
  cfg.setEntry(0);
  cfg.addEdge(0, 1);
  cfg.addEdge(1, 2);
  cfg.addEdge(1, 6);
  cfg.addEdge(2, 3);
  cfg.addEdge(2, 4);
  cfg.addEdge(2, 5);
  cfg.addEdge(3, 2);
  cfg.addEdge(4, 2);
  cfg.addEdge(5, 1);

  LoopAnalysis la(cfg);

  CHECK(la.unreachableBlocks().empty());
  CHECK(la.loops().size() == 2);
  const std::vector<std::pair<int, int>> expectedBackEdges{
      {3, 2}, {4, 2}, {5, 1}};
  CHECK(la.backEdges() == expectedBackEdges);

  const Loop *inner = la.loopFor(3);
  const Loop *outer = la.loopFor(1);
  CHECK(inner != nullptr && outer != nullptr);
  CHECK(inner->header == 2);
  CHECK(outer->header == 1);

  // Inner loop: merged body from both back edges, two latches.
  CHECK(eq(inner->blocks, {2, 3, 4}));
  CHECK(eq(inner->latches, {3, 4}));
  // Header 2's only outside pred is 1, but 1 also branches to 6, so no
  // preheader exists.
  CHECK(inner->preheader == -1);
  CHECK(eq(inner->exitingBlocks, {2}));
  CHECK(eq(inner->exitBlocks, {5}));
  CHECK(inner->dedicatedExits);

  // Outer loop.
  CHECK(eq(outer->blocks, {1, 2, 3, 4, 5}));
  CHECK(eq(outer->latches, {5}));
  CHECK(outer->preheader == 0);
  CHECK(eq(outer->exitingBlocks, {1}));
  CHECK(eq(outer->exitBlocks, {6}));
  CHECK(outer->dedicatedExits);

  // Nest tree: one top-level loop, inner is its only child.
  CHECK(la.topLevelLoops().size() == 1);
  CHECK(la.topLevelLoops()[0] == outer);
  CHECK(inner->parent == outer);
  CHECK(outer->children.size() == 1 && outer->children[0] == inner);
  CHECK(inner->depth() == 2 && outer->depth() == 1);

  // Innermost-loop mapping.
  CHECK(la.loopFor(2) == inner);
  CHECK(la.loopFor(4) == inner);
  CHECK(la.loopFor(5) == outer);
  CHECK(la.loopFor(0) == nullptr);
  CHECK(la.loopFor(6) == nullptr);

  // Dominators sanity.
  CHECK(la.dominates(1, 5));
  CHECK(la.dominates(2, 3));
  CHECK(!la.dominates(3, 4));
  CHECK(la.idom(0) == -1);
  CHECK(la.idom(1) == 0);

  CHECK(la.irreducibleRegions().empty());
}

// Graph B: single loop with two back edges to the same header.
//
//   0 -> 1
//   1 -> 2, 5
//   2 -> 3, 4
//   3 -> 1           (latch)
//   4 -> 1           (latch)
static void testMultiBackEdgeLoop() {
  CFG cfg;
  for (int i = 0; i < 6; ++i)
    cfg.addBlock();
  cfg.setEntry(0);
  cfg.addEdge(0, 1);
  cfg.addEdge(1, 2);
  cfg.addEdge(1, 5);
  cfg.addEdge(2, 3);
  cfg.addEdge(2, 4);
  cfg.addEdge(3, 1);
  cfg.addEdge(4, 1);

  LoopAnalysis la(cfg);

  CHECK(la.loops().size() == 1);
  const Loop *loop = la.loops()[0].get();
  CHECK(loop->header == 1);
  CHECK(eq(loop->blocks, {1, 2, 3, 4}));
  CHECK(eq(loop->latches, {3, 4}));
  CHECK(loop->preheader == 0);
  CHECK(eq(loop->exitingBlocks, {1}));
  CHECK(eq(loop->exitBlocks, {5}));
  CHECK(loop->dedicatedExits);
  CHECK(la.topLevelLoops().size() == 1);
  CHECK(la.irreducibleRegions().empty());
}

// Graph C: exit block shared with code outside the loop => not dedicated.
//
//   0 -> 1, 3
//   1 -> 2, 3
//   2 -> 1           (latch)
static void testNonDedicatedExits() {
  CFG cfg;
  for (int i = 0; i < 4; ++i)
    cfg.addBlock();
  cfg.setEntry(0);
  cfg.addEdge(0, 1);
  cfg.addEdge(0, 3);
  cfg.addEdge(1, 2);
  cfg.addEdge(1, 3);
  cfg.addEdge(2, 1);

  LoopAnalysis la(cfg);

  CHECK(la.loops().size() == 1);
  const Loop *loop = la.loops()[0].get();
  CHECK(eq(loop->blocks, {1, 2}));
  CHECK(eq(loop->latches, {2}));
  CHECK(eq(loop->exitingBlocks, {1}));
  CHECK(eq(loop->exitBlocks, {3}));
  // Exit block 3 is also reached from 0 (outside the loop).
  CHECK(!loop->dedicatedExits);
  CHECK(loop->preheader == -1); // 0 has two successors
  CHECK(la.irreducibleRegions().empty());
}

// Graph D: irreducible double-entry region plus unreachable pruning.
//
//   0 -> 1, 2        (entries into the cycle on both sides)
//   1 -> 2, 3
//   2 -> 1, 3        (1 <-> 2 cycle with two entries: irreducible)
//   4 -> 4           (unreachable self-loop, must be pruned)
static void testIrreducibleAndUnreachable() {
  CFG cfg;
  for (int i = 0; i < 5; ++i)
    cfg.addBlock();
  cfg.setEntry(0);
  cfg.addEdge(0, 1);
  cfg.addEdge(0, 2);
  cfg.addEdge(1, 2);
  cfg.addEdge(1, 3);
  cfg.addEdge(2, 1);
  cfg.addEdge(2, 3);
  cfg.addEdge(4, 4);

  LoopAnalysis la(cfg);

  // Unreachable block 4 is pruned: no loop, no back edge, no dominator.
  CHECK(eq(la.unreachableBlocks(), {4}));
  CHECK(!la.isReachable(4));
  CHECK(la.idom(4) == -1);
  CHECK(la.loops().empty());
  CHECK(la.backEdges().empty());
  CHECK(la.loopFor(4) == nullptr);
  CHECK(!la.inIrreducibleRegion(4));

  // Neither 1 nor 2 dominates the other.
  CHECK(!la.dominates(1, 2));
  CHECK(!la.dominates(2, 1));

  // One irreducible region {1, 2} with two entry blocks.
  CHECK(la.irreducibleRegions().size() == 1);
  const auto &region = la.irreducibleRegions()[0];
  CHECK(eq(region.blocks, {1, 2}));
  CHECK(eq(region.entryBlocks, {1, 2}));
  CHECK(la.inIrreducibleRegion(1));
  CHECK(la.inIrreducibleRegion(2));
  CHECK(!la.inIrreducibleRegion(0));
  CHECK(!la.inIrreducibleRegion(3));
  CHECK(la.irreducibleRegionOf(1) == region.id);
}

// Graph E: single-block self loop plus a reducible loop next to an
// irreducible region, ensuring SCC classification separates the two.
//
//   0 -> 1
//   1 -> 1, 2        (self loop on 1)
//   2 -> 3, 4
//   3 -> 4
//   4 -> 3           (3 <-> 4 irreducible: entries from 2 into both)
//   3 -> 5
//   4 -> 5
static void testSelfLoopAndMixedReducibility() {
  CFG cfg;
  for (int i = 0; i < 6; ++i)
    cfg.addBlock();
  cfg.setEntry(0);
  cfg.addEdge(0, 1);
  cfg.addEdge(1, 1);
  cfg.addEdge(1, 2);
  cfg.addEdge(2, 3);
  cfg.addEdge(2, 4);
  cfg.addEdge(3, 4);
  cfg.addEdge(4, 3);
  cfg.addEdge(3, 5);
  cfg.addEdge(4, 5);

  LoopAnalysis la(cfg);

  CHECK(la.loops().size() == 1);
  const Loop *loop = la.loops()[0].get();
  CHECK(loop->header == 1);
  CHECK(eq(loop->blocks, {1}));
  CHECK(eq(loop->latches, {1}));
  CHECK(loop->preheader == 0);
  CHECK(eq(loop->exitingBlocks, {1}));
  CHECK(eq(loop->exitBlocks, {2}));
  CHECK(loop->dedicatedExits);

  CHECK(la.irreducibleRegions().size() == 1);
  const auto &region = la.irreducibleRegions()[0];
  CHECK(eq(region.blocks, {3, 4}));
  CHECK(eq(region.entryBlocks, {3, 4}));
}

int main() {
  testNestedSharedHeader();
  testMultiBackEdgeLoop();
  testNonDedicatedExits();
  testIrreducibleAndUnreachable();
  testSelfLoopAndMixedReducibility();

  std::fprintf(stderr, "%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
