#include "test_framework.hpp"

#include "cgv2/cgroup_tree.hpp"
#include "cgv2/oom.hpp"

#include <cstddef>

using namespace cgv2;

namespace {

struct OomFixture {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* group = nullptr;
  Node* g1 = nullptr;
  Node* g2 = nullptr;
  Node* solo = nullptr;

  OomFixture() {
    group = tree.createChild(root, "group");
    g1 = tree.createChild(group, "g1");
    g2 = tree.createChild(group, "g2");
    solo = tree.createChild(root, "solo");
    tree.setOomGroup(group, true);
    tree.attachProcess(g1, 11, 500, 100U);
    tree.attachProcess(g2, 12, 600, 200U);
    tree.attachProcess(solo, 13, 300, 300U);
  }
};

bool containsPid(const OomPlan& plan, Pid pid) {
  for (const OomVictim& victim : plan.victims) {
    if (victim.pid == pid) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(oom_selects_highest_score_individual) {
  OomFixture fixture;
  fixture.tree.setProcessOomScoreAdj(13, 900);
  const OomPlan plan = selectOomVictims(*fixture.root);
  CHECK(!plan.wholeGroup);
  CHECK_EQ(plan.victims.size(), 1U);
  CHECK_EQ(plan.victims.front().pid, static_cast<Pid>(13));
  CHECK(!containsPid(plan, 12));
  fixture.tree.verifyConservation();
}

TEST(oom_group_kills_whole_subtree_atomically) {
  OomFixture fixture;
  fixture.tree.setProcessOomScoreAdj(11, 700);
  fixture.tree.setProcessOomScoreAdj(12, 650);

  const OomPlan plan = selectOomVictims(*fixture.root);
  CHECK(plan.wholeGroup);
  CHECK_EQ(plan.group, fixture.group);
  CHECK_EQ(plan.victims.size(), 2U);
  CHECK_EQ(plan.victims[0].pid, static_cast<Pid>(11));
  CHECK_EQ(plan.victims[1].pid, static_cast<Pid>(12));
  CHECK(containsPid(plan, 11));
  CHECK(containsPid(plan, 12));
  CHECK(!containsPid(plan, 13));
  fixture.tree.verifyConservation();
}

TEST(oom_group_selection_from_scope_still_kills_outside_scope) {
  OomFixture fixture;
  const OomPlan plan = selectOomVictims(*fixture.g1);
  CHECK(plan.wholeGroup);
  CHECK_EQ(plan.group, fixture.group);
  CHECK_EQ(plan.victims.size(), 2U);
  CHECK(containsPid(plan, 11));
  CHECK(containsPid(plan, 12));
  fixture.tree.verifyConservation();
}

TEST(oom_higher_individual_score_beats_group) {
  OomFixture fixture;
  fixture.tree.setProcessOomScoreAdj(13, 900);
  const OomPlan plan = selectOomVictims(*fixture.root);
  CHECK(!plan.wholeGroup);
  CHECK_EQ(plan.victims.size(), 1U);
  CHECK_EQ(plan.victims.front().pid, static_cast<Pid>(13));
  CHECK_EQ(plan.victims.front().oomScoreAdj, 900);
  fixture.tree.verifyConservation();
}

TEST(oom_empty_tree_has_no_victims) {
  CgroupTree tree;
  Node* leaf = tree.createChild(&tree.root(), "leaf");
  const OomPlan plan = selectOomVictims(*leaf);
  CHECK(plan.empty());
  CHECK(!plan.wholeGroup);
}

TEST(oom_root_level_group_includes_every_process) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");
  tree.setOomGroup(root, true);
  tree.attachProcess(a, 21, -500, 100U);
  tree.attachProcess(b, 22, 400, 200U);

  const OomPlan plan = selectOomVictims(*a);
  CHECK(plan.wholeGroup);
  CHECK_EQ(plan.group, root);
  CHECK_EQ(plan.victims.size(), 2U);
  CHECK_EQ(plan.victims[0].pid, static_cast<Pid>(22));
  CHECK_EQ(plan.victims[1].pid, static_cast<Pid>(21));
  tree.verifyConservation();
}
