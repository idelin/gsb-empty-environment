#include "test_helpers.hpp"

using namespace cgbpf_test;

CGBPF_TEST(empty_tree_is_rejected) {
  Auditor auditor;
  AuditConfig config;
  AuditResult result = auditor.audit({}, config);
  CGBPF_REQUIRE(!result.ok());
  CGBPF_REQUIRE(has_code(result, AuditCode::EMPTY_TREE));
}

CGBPF_TEST(duplicate_cgroup_ids_are_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/sys/fs/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant-a",
                            cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(2U, 1U, "/tenant-b",
                            cgbpf::NodeRole::TENANT_PARENT));
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::DUPLICATE_CGROUP_ID));
}

CGBPF_TEST(orphan_node_with_unknown_parent_is_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/sys/fs/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 99U, "/orphan",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::ORPHAN_NODE));
}

CGBPF_TEST(multiple_roots_are_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/root-a",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 2U, "/root-b",
                            cgbpf::NodeRole::HOST_ROOT, true));
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::MULTIPLE_ROOTS));
}

CGBPF_TEST(cyclic_tree_is_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/sys/fs/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/a", cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(3U, 2U, "/a/b",
                            cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(4U, 3U, "/a/b/c",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // Close a cycle back into node 3.
  nodes[2].parent_id = 4U;
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::CYCLE_DETECTED));
}

CGBPF_TEST(depth_limit_is_enforced) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  for (std::uint32_t i = 2U; i <= 6U; ++i) {
    nodes.push_back(make_node(i, i - 1U, "/n" + std::to_string(i),
                              cgbpf::NodeRole::TENANT_PARENT));
  }
  Auditor auditor;
  AuditConfig config;
  config.max_depth = 3U;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::TREE_DEPTH_EXCEEDED));
}

CGBPF_TEST(override_and_multi_together_is_invalid) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE | cgbpf::BPF_F_ALLOW_MULTI,
                 {11U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::INVALID_FLAG_COMBINATION));
}

CGBPF_TEST(unknown_flag_bits_are_invalid) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes[0].mount_points[ING] = make_mount(0x80U, {12U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::INVALID_FLAG_COMBINATION));
}

CGBPF_TEST(none_mode_rejects_multiple_local_programs) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_NONE, {11U, 12U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::NONE_MODE_MULTIPLE_PROGS));
}

CGBPF_TEST(duplicate_prog_id_on_one_node_is_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {11U, 11U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::DUPLICATE_PROG_ID));
}

CGBPF_TEST(ancestor_none_blocks_descendant_attachments) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant",
                            cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(3U, 2U, "/tenant/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_NONE, {100U});
  nodes[2].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_NONE, {101U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(has_code(result, AuditCode::ANCESTOR_NONE_CONFLICT));
  CGBPF_REQUIRE_EQ(first_of(result, AuditCode::ANCESTOR_NONE_CONFLICT)
                       .cgroup_id,
                   3U);
}

CGBPF_TEST(multi_ancestor_rejects_override_descendant) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {100U});
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {101U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(
      has_code(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG));
}

CGBPF_TEST(multi_ancestor_rejects_none_descendant) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[EGR] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {100U});
  nodes[1].mount_points[EGR] =
      make_mount(cgbpf::BPF_F_ALLOW_NONE, {101U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(
      has_code(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG));
}

CGBPF_TEST(override_ancestor_rejects_multi_descendant) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {100U});
  nodes[1].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});
  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(
      has_code(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG));
}
