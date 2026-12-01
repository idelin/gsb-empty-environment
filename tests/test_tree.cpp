#include "test_framework.hpp"

#include "cgv2/cgroup_tree.hpp"

using namespace cgv2;

TEST(tree_paths_and_children) {
  CgroupTree tree;
  Node* a = tree.createChild(&tree.root(), "a");
  Node* a1 = tree.createChild(a, "a1");
  CHECK_EQ(tree.find("/")->name(), std::string("/"));
  CHECK_EQ(tree.find("/a"), a);
  CHECK_EQ(tree.find("/a/a1"), a1);
  CHECK_EQ(a1->path(), std::string("/a/a1"));
  CHECK_EQ(tree.root().subtreeProcessCount(), 0U);
  CHECK_THROWS_AS(tree.find("/missing"), NotFoundError);
  CHECK_THROWS_AS(tree.createChild(a, "a1"), HierarchyError);
  CHECK_THROWS_AS(tree.createChild(a, ""), HierarchyError);
  CHECK_THROWS_AS(tree.createChild(a, "bad/name"), HierarchyError);
  tree.verifyConservation();
}

TEST(tree_no_internal_processes) {
  CgroupTree tree;
  Node* a = tree.createChild(&tree.root(), "a");
  Node* a1 = tree.createChild(a, "a1");

  CHECK_THROWS_AS(tree.attachProcess(a, 100, 0, 64U), HierarchyError);
  CHECK_NO_THROW(tree.attachProcess(a1, 100, 0, 64U));
  CHECK_THROWS_AS(tree.createChild(a1, "nested"), HierarchyError);
  CHECK_THROWS_AS(tree.enableSubtreeController(a1, Controller::Memory),
                  HierarchyError);
  // The root is exempt from the no-internal-processes constraint.
  CHECK_NO_THROW(tree.attachProcess(&tree.root(), 200, 0, 32U));
  tree.verifyConservation();
}

TEST(tree_controller_delegation) {
  CgroupTree tree;
  Node* a = tree.createChild(&tree.root(), "a");
  tree.removeNode(a);

  CHECK_NO_THROW(tree.disableSubtreeController(&tree.root(),
                                                Controller::Memory));
  Node* b = tree.createChild(&tree.root(), "b");
  CHECK(!b->hasController(Controller::Memory));
  CHECK_THROWS_AS(tree.setMemoryMin(b, 100U), ControllerError);
  CHECK_THROWS_AS(tree.enableSubtreeController(b, Controller::Memory),
                  ControllerError);

  CHECK_NO_THROW(tree.enableSubtreeController(&tree.root(), Controller::Memory));
  CHECK(b->hasController(Controller::Memory));
  CHECK_NO_THROW(tree.setMemoryMin(b, 100U));

  Node* child = tree.createChild(b, "child");
  CHECK(child != nullptr);
  CHECK_THROWS_AS(tree.disableSubtreeController(&tree.root(),
                                                Controller::Memory),
                  HierarchyError);
  CHECK_NO_THROW(tree.enableSubtreeController(b, Controller::Memory));
  CHECK_NO_THROW(tree.enableSubtreeController(b, Controller::Io));
  CHECK_THROWS_AS(tree.disableSubtreeController(b, Controller::Io),
                  HierarchyError);
  CHECK_THROWS_AS(tree.disableSubtreeController(b, Controller::Cpu),
                  HierarchyError);
  Node* leaf2 = tree.createChild(tree.find("/"), "leaf2");
  CHECK_NO_THROW(tree.disableSubtreeController(leaf2, Controller::Cpu));
  CHECK_THROWS_AS(tree.disableSubtreeController(leaf2, Controller::Cpu),
                  ControllerError);
  tree.verifyConservation();
}

TEST(tree_remove_and_illegal_operations) {
  CgroupTree tree;
  Node* a = tree.createChild(&tree.root(), "a");
  Node* a1 = tree.createChild(a, "a1");
  tree.setBaseUsage(a1, 128U);
  tree.attachProcess(a1, 42, 30, 64U);

  CHECK_THROWS_AS(tree.removeNode(&tree.root()), HierarchyError);
  CHECK_THROWS_AS(tree.removeNode(a), HierarchyError);
  CHECK_THROWS_AS(tree.removeNode(a1), HierarchyError);
  CHECK_THROWS_AS(tree.moveProcess(42, a), HierarchyError);
  CHECK_THROWS_AS(tree.attachProcess(a1, 42, 0, 0U), HierarchyError);
  CHECK_THROWS_AS(tree.attachProcess(a1, 43, 2000, 0U), HierarchyError);
  CHECK_THROWS_AS(tree.attachProcess(a1, 0, 0, 0U), HierarchyError);

  tree.setProcessMemoryBytes(42, 100U);
  tree.setProcessOomScoreAdj(42, 90);
  CHECK_EQ(tree.findProcess(42)->memoryBytes, 100U);
  CHECK_EQ(tree.findProcess(42)->oomScoreAdj, 90);
  CHECK_THROWS_AS(tree.setProcessOomScoreAdj(42, 1001), HierarchyError);
  CHECK_THROWS_AS(tree.detachProcess(999), NotFoundError);

  tree.detachProcess(42);
  tree.setBaseUsage(a1, 0U);
  CHECK_NO_THROW(tree.removeNode(a1));
  tree.verifyConservation();
}

TEST(tree_statistics_are_conserved_on_migration) {
  CgroupTree tree;
  Node* root = &tree.root();
  Node* a = tree.createChild(root, "a");
  Node* b = tree.createChild(root, "b");
  Node* a1 = tree.createChild(a, "a1");

  tree.setBaseUsage(root, 400U);
  tree.setBaseUsage(a1, 300U);
  tree.attachProcess(a1, 11, 100, 200U);
  tree.setBaseUsage(b, 200U);
  tree.attachProcess(b, 12, 50, 100U);

  CHECK_EQ(root->current(), 1200U);
  CHECK_EQ(root->subtreeProcessCount(), 2U);
  tree.verifyConservation();

  tree.moveProcess(11, b);
  CHECK_EQ(root->current(), 1200U);
  CHECK_EQ(a1->current(), 300U);
  CHECK_EQ(b->current(), 500U);
  CHECK_EQ(root->subtreeProcessCount(), 2U);
  CHECK_EQ(a1->subtreeProcessCount(), 0U);
  CHECK_EQ(b->subtreeProcessCount(), 2U);
  tree.verifyConservation();

  tree.detachProcess(12);
  CHECK_EQ(root->current(), 1100U);
  CHECK_EQ(b->current(), 400U);
  CHECK_EQ(root->subtreeProcessCount(), 1U);
  tree.verifyConservation();

  tree.setBaseUsage(a1, 0U);
  CHECK_EQ(root->current(), 800U);
  tree.removeNode(a1);
  CHECK_EQ(root->current(), 800U);
  CHECK_EQ(root->subtreeProcessCount(), 1U);
  tree.verifyConservation();
}
