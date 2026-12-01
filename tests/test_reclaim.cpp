#include "test_framework.hpp"

#include "cgv2/cgroup_tree.hpp"
#include "cgv2/governor.hpp"
#include "cgv2/psi.hpp"
#include "cgv2/reclaim.hpp"

#include <cstdint>

using namespace cgv2;

namespace {

const ReclaimSlice* findSlice(const ReclaimPlan& plan, const Node* node) {
  for (const ReclaimSlice& slice : plan.slices) {
    if (slice.node == node) {
      return &slice;
    }
  }
  return nullptr;
}

Bytes sliceBytes(const ReclaimPlan& plan, const Node* node) {
  const ReclaimSlice* slice = findSlice(plan, node);
  return slice == nullptr ? 0U : slice->bytes;
}

}  // namespace

TEST(reclaim_at_memory_max_targets_pages_above_min) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  Node* l1 = tree.createChild(app, "l1");
  Node* l2 = tree.createChild(app, "l2");

  tree.setMemoryMin(root, 1024U);
  tree.setMemoryMin(app, 1024U);
  tree.setMemoryHigh(app, kUnlimited);
  tree.setMemoryMax(app, 12288U);
  tree.setBaseUsage(l1, 4096U);
  tree.setBaseUsage(l2, 8192U);

  Governor governor;
  Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Reclaim);
  CHECK_EQ(decision.reclaim.targetBytes, 11264U);
  CHECK_EQ(decision.reclaim.targetPages, 3U);
  CHECK_EQ(decision.reclaim.allocatedBytes, 11264U);
  CHECK_EQ(decision.reclaim.allocatedPages, 3U);

  const Bytes bytes1 = sliceBytes(decision.reclaim, l1);
  const Bytes bytes2 = sliceBytes(decision.reclaim, l2);
  CHECK(bytes1 > 0U);
  CHECK(bytes2 > 0U);
  CHECK(bytes1 <= 4096U);
  CHECK(bytes2 <= 8192U);
  CHECK(bytes1 <= l1->current());
  CHECK(bytes2 <= l2->current());
  tree.verifyConservation();
}

TEST(reclaim_never_crosses_effective_memory_min) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  Node* l1 = tree.createChild(app, "l1");
  Node* l2 = tree.createChild(app, "l2");

  tree.setMemoryMin(root, 8192U);
  tree.setMemoryMin(app, 8192U);
  tree.setMemoryMax(app, 12288U);
  tree.setMemoryMin(l1, 2048U);
  tree.setMemoryMin(l2, 4096U);
  tree.setBaseUsage(l1, 4096U);
  tree.setBaseUsage(l2, 8192U);

  Governor governor;
  Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Reclaim);
  CHECK_EQ(decision.reclaim.targetBytes, 4096U);

  const EffectiveProtection p1 = tree.effectiveProtection(l1);
  const EffectiveProtection p2 = tree.effectiveProtection(l2);
  CHECK_EQ(p1.effectiveMin, 2048U);
  CHECK_EQ(p2.effectiveMin, 4096U);

  const Bytes bytes1 = sliceBytes(decision.reclaim, l1);
  const Bytes bytes2 = sliceBytes(decision.reclaim, l2);
  CHECK(bytes1 <= l1->current() - p1.effectiveMin);
  CHECK(bytes2 <= l2->current() - p2.effectiveMin);
  CHECK(l1->current() - bytes1 >= p1.effectiveMin);
  CHECK(l2->current() - bytes2 >= p2.effectiveMin);
  CHECK_EQ(bytes1 + bytes2, 4096U);
  tree.verifyConservation();
}

TEST(reclaim_high_limit_and_page_conversion) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  Node* l1 = tree.createChild(app, "l1");
  Node* l2 = tree.createChild(app, "l2");

  tree.setMemoryHigh(app, 4096U);
  tree.setBaseUsage(l1, 4096U);
  tree.setBaseUsage(l2, 4096U);

  Governor governor;
  Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Reclaim);
  CHECK_EQ(decision.reclaim.targetBytes, 4096U);
  CHECK_EQ(decision.reclaim.targetPages, 1U);
  CHECK_EQ(decision.reclaim.allocatedBytes, 4096U);
  CHECK_EQ(decision.reclaim.allocatedPages, 1U);
  CHECK_EQ(sliceBytes(decision.reclaim, l1), 2048U);
  CHECK_EQ(sliceBytes(decision.reclaim, l2), 2048U);
  tree.verifyConservation();
}

TEST(reclaim_never_crosses_intermediate_node_min) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  Node* l1 = tree.createChild(app, "l1");
  Node* l2 = tree.createChild(app, "l2");

  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(app, 1000U);
  tree.setMemoryHigh(app, 0U);
  tree.setMemoryMin(l1, 300U);
  tree.setMemoryMin(l2, 100U);
  tree.setBaseUsage(l1, 2500U);
  tree.setBaseUsage(l2, 2500U);

  Governor governor;
  const Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Reclaim);
  // The target is capped by app's own immediately reclaimable bytes.
  CHECK_EQ(decision.reclaim.targetBytes, 4000U);

  // app's own effective min is 1000; even though the leaves could be reduced
  // to 300+100, the allocator must stop at app's protection line.
  CHECK_EQ(decision.reclaim.allocatedBytes, 4000U);
  CHECK_EQ(app->current() - decision.reclaim.allocatedBytes, 1000U);

  // An explicit over-target plan must still obey app's protection.
  const ReclaimPlan aggressive =
      buildReclaimPlan(app, 5000U, kDefaultPageSize);
  CHECK_EQ(aggressive.allocatedBytes, 4000U);
  CHECK_EQ(app->current() - aggressive.allocatedBytes, 1000U);
  CHECK(l1->current() - sliceBytes(aggressive, l1) >= 300U);
  CHECK(l2->current() - sliceBytes(aggressive, l2) >= 100U);
  CHECK_EQ(sliceBytes(aggressive, l1) + sliceBytes(aggressive, l2),
           aggressive.allocatedBytes);
  tree.verifyConservation();
}

TEST(reclaim_first_pass_respects_memory_low) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  Node* l1 = tree.createChild(app, "l1");
  Node* l2 = tree.createChild(app, "l2");

  tree.setMemoryLow(root, 8192U);
  tree.setMemoryLow(app, 4096U);
  tree.setMemoryLow(l1, 2048U);
  tree.setMemoryHigh(app, 5000U);
  tree.setBaseUsage(l1, 3000U);
  tree.setBaseUsage(l2, 3000U);

  CHECK_EQ(tree.effectiveProtection(app).effectiveLow, 4096U);
  CHECK_EQ(tree.effectiveProtection(l1).effectiveLow, 2048U);
  CHECK_EQ(tree.effectiveProtection(l2).effectiveLow, 0U);

  const ReclaimPlan plan = buildReclaimPlan(app, 1000U, kDefaultPageSize);
  CHECK_EQ(plan.targetBytes, 1000U);
  CHECK_EQ(plan.allocatedBytes, 1000U);
  const Bytes bytes1 = sliceBytes(plan, l1);
  const Bytes bytes2 = sliceBytes(plan, l2);
  CHECK(bytes1 <= 3000U - 2048U);
  CHECK(bytes2 <= 3000U);
  CHECK(l1->current() - bytes1 >= 2048U);
  CHECK_EQ(bytes1 + bytes2, 1000U);

  // If the target exceeds the space above memory.low, the second pass may
  // consume the region down to memory.min but must still not cross it.
  const ReclaimPlan deep = buildReclaimPlan(app, 3000U, kDefaultPageSize);
  const Bytes deep1 = sliceBytes(deep, l1);
  const Bytes deep2 = sliceBytes(deep, l2);
  CHECK(deep1 <= 3000U - 0U);
  CHECK(deep2 <= 3000U - 0U);
  CHECK_EQ(deep1 + deep2, 3000U);
  tree.verifyConservation();
}

TEST(governor_soft_throttle_from_cpu_psi) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  tree.setMemoryHigh(app, 4096U);
  tree.setMemoryMax(app, 8192U);
  tree.setBaseUsage(app, 1024U);

  PressureSnapshot pressure;
  pressure.cpu.someAvg10 = parseAvg10("50.00");
  tree.setPsi(app, pressure);

  Governor governor;
  const Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::SoftThrottle);
  CHECK(decision.throttle.cpuMaxFraction < FixedQ32::fromInteger(1U));
  CHECK(decision.throttle.cpuMaxFraction >=
        governor.config().minimumCpuFraction);
  CHECK_EQ(decision.reclaim.targetBytes, 0U);

  governor.step(root);
  CHECK(app->pressureState() == PressureState::SoftThrottle);
  tree.verifyConservation();
}

TEST(governor_normal_pressure_keeps_full_bandwidth) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  tree.setMemoryHigh(app, 4096U);
  tree.setMemoryMax(app, 8192U);
  tree.setBaseUsage(app, 1024U);

  Governor governor;
  const Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Normal);
  CHECK_EQ(decision.throttle.cpuMaxFraction.raw(),
           FixedQ32::fromInteger(1U).raw());
  CHECK_EQ(decision.throttle.ioMaxFraction.raw(),
           FixedQ32::fromInteger(1U).raw());
  CHECK(decision.reclaim.empty());
  tree.verifyConservation();
}

TEST(governor_oom_when_max_reached_and_unreclaimable) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(app, 1000U);
  tree.setMemoryMax(app, 1000U);
  tree.attachProcess(app, 42, 100, 1000U);

  Governor governor;
  const Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Oom);
  CHECK_EQ(decision.reclaim.allocatedBytes, 0U);
  CHECK_EQ(decision.oom.victims.size(), 1U);
  CHECK_EQ(decision.oom.victims.front().pid, static_cast<Pid>(42));
  CHECK(!decision.oom.wholeGroup);

  governor.step(root);
  CHECK(app->pressureState() == PressureState::Oom);
  tree.verifyConservation();
}

TEST(governor_oom_from_full_psi_at_max) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* app = tree.createChild(root, "app");
  tree.setMemoryMax(app, 4000U);
  tree.setMemoryHigh(app, 3000U);
  tree.attachProcess(app, 7, 0, 4000U);

  PressureSnapshot pressure;
  pressure.memory.fullAvg10 = parseAvg10("80.00");
  pressure.memory.someAvg10 = parseAvg10("90.00");
  tree.setPsi(app, pressure);

  Governor governor;
  const Decision decision = governor.evaluate(root);
  CHECK(decision.state == PressureState::Oom);
  CHECK(!decision.oom.empty());
  tree.verifyConservation();
}
