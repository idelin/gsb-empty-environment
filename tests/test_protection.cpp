#include "test_framework.hpp"

#include "cgv2/cgroup_tree.hpp"
#include "cgv2/protection.hpp"

using namespace cgv2;

TEST(protection_single_level_proportional_apportionment) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");

  tree.setMemoryMin(root, 1000U);
  tree.setMemoryLow(root, 1000U);
  tree.setMemoryMin(a, 600U);
  tree.setMemoryLow(a, 600U);
  tree.setMemoryMin(b, 600U);
  tree.setMemoryLow(b, 600U);

  const EffectiveProtection pa = tree.effectiveProtection(a);
  const EffectiveProtection pb = tree.effectiveProtection(b);
  CHECK_EQ(pa.configuredMin, 600U);
  CHECK_EQ(pa.effectiveMin, 500U);
  CHECK_EQ(pb.effectiveMin, 500U);
  CHECK_EQ(pa.effectiveLow, 500U);
  CHECK_EQ(pb.effectiveLow, 500U);
  CHECK_EQ(pa.effectiveMin + pb.effectiveMin, 1000U);
  tree.verifyConservation();

  tree.setMemoryMin(b, 400U);
  tree.setMemoryLow(b, 400U);
  CHECK_EQ(tree.effectiveProtection(a).effectiveMin, 600U);
  CHECK_EQ(tree.effectiveProtection(b).effectiveMin, 400U);
  tree.verifyConservation();
}

TEST(protection_multi_level_nested_formula) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");
  Node* a1 = tree.createChild(a, "a1");
  Node* a2 = tree.createChild(a, "a2");
  Node* a1c = tree.createChild(a1, "a1c");

  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(a, 600U);
  tree.setMemoryMin(b, 600U);
  tree.setMemoryMin(a1, 600U);
  tree.setMemoryMin(a2, 300U);
  tree.setMemoryMin(a1c, 400U);

  const EffectiveProtection pa = tree.effectiveProtection(a);
  CHECK_EQ(pa.effectiveMin, 500U);

  const EffectiveProtection pa1 = tree.effectiveProtection(a1);
  const EffectiveProtection pa2 = tree.effectiveProtection(a2);
  CHECK_EQ(pa1.effectiveMin, 333U);
  CHECK_EQ(pa2.effectiveMin, 166U);
  CHECK(pa1.effectiveMin + pa2.effectiveMin <= pa.effectiveMin);

  const EffectiveProtection pa1c = tree.effectiveProtection(a1c);
  CHECK_EQ(pa1c.configuredMin, 400U);
  CHECK_EQ(pa1c.effectiveMin, 333U);

  tree.setMemoryLow(root, 1000U);
  tree.setMemoryLow(a, 600U);
  tree.setMemoryLow(b, 600U);
  tree.setMemoryLow(a1, 600U);
  tree.setMemoryLow(a2, 300U);
  CHECK_EQ(tree.effectiveProtection(a).effectiveLow, 500U);
  CHECK_EQ(tree.effectiveProtection(a1).effectiveLow, 333U);
  CHECK_EQ(tree.effectiveProtection(a2).effectiveLow, 166U);
  tree.verifyConservation();
}

TEST(protection_accounts_for_parent_direct_usage) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");

  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(a, 600U);
  tree.setMemoryMin(b, 600U);
  tree.setBaseUsage(root, 200U);

  CHECK_EQ(tree.effectiveProtection(a).effectiveMin, 400U);
  CHECK_EQ(tree.effectiveProtection(b).effectiveMin, 400U);
  tree.verifyConservation();
}

TEST(protection_recomputes_after_process_migration) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");
  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(a, 600U);
  tree.setMemoryMin(b, 600U);

  // The root is exempt from No Internal Processes and its direct usage
  // reduces the quota available to children.
  tree.attachProcess(root, 1, 0, 200U);
  CHECK_EQ(tree.effectiveProtection(a).effectiveMin, 400U);
  CHECK_EQ(tree.effectiveProtection(b).effectiveMin, 400U);

  tree.moveProcess(1, a);
  CHECK_EQ(tree.effectiveProtection(a).effectiveMin, 500U);
  CHECK_EQ(tree.effectiveProtection(b).effectiveMin, 500U);
  tree.verifyConservation();
}

TEST(protection_apportion_helper_and_recompute) {
  CHECK_EQ(apportionProtection(1000U, 600U, 1200U), 500U);
  CHECK_EQ(apportionProtection(1000U, 600U, 1000U), 600U);
  CHECK_EQ(apportionProtection(0U, 600U, 1200U), 0U);
  CHECK_EQ(apportionProtection(10U, 600U, 0U), 0U);
  CHECK_EQ(apportionProtection(kU64Max, kU64Max, kU64Max), kU64Max);

  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* a1 = tree.createChild(a, "a1");
  Node* a2 = tree.createChild(a, "a2");
  tree.setMemoryMin(root, 1000U);
  tree.setMemoryMin(a, 1000U);
  tree.setMemoryMin(a1, 700U);
  tree.setMemoryMin(a2, 300U);
  CHECK_EQ(tree.effectiveProtection(a1).effectiveMin, 700U);
  CHECK_EQ(tree.effectiveProtection(a2).effectiveMin, 300U);

  tree.setMemoryMin(a1, 0U);
  CHECK_EQ(tree.effectiveProtection(a1).effectiveMin, 0U);
  tree.setMemoryMin(a2, 0U);
  CHECK_EQ(tree.effectiveProtection(a2).effectiveMin, 0U);
  tree.verifyConservation();
}
