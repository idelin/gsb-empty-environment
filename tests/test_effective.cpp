#include "test_helpers.hpp"

using namespace cgbpf_test;

CGBPF_TEST(valid_multi_layer_tree_passes_and_accumulates_effective) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/sys/fs/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant-a",
                            cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(3U, 2U, "/tenant-a/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // Root/tenant layers stack mandatory filters with MULTI; the leaf adds a
  // local extra filter in the same mode.
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});
  nodes[0].mount_points[EGR] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {301U});
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {102U});
  nodes[2].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {103U});
  nodes[2].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {202U});

  AuditConfig config = baseline_config();
  config.device_programs.push_back(deny_all_device_program(101U));
  config.device_programs.push_back(deny_all_device_program(102U));
  config.device_programs.push_back(deny_all_device_program(103U));
  config.net_programs.push_back(metadata_block_program(201U));
  config.net_programs.push_back(metadata_block_program(202U));
  config.net_programs.push_back(metadata_block_program(301U));

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(result.ok());

  const auto& leaf_effective = result.effective[2];
  CGBPF_REQUIRE_EQ(leaf_effective[DEV].size(), 3U);
  CGBPF_REQUIRE_EQ(leaf_effective[DEV][0], 101U);
  CGBPF_REQUIRE_EQ(leaf_effective[DEV][1], 102U);
  CGBPF_REQUIRE_EQ(leaf_effective[DEV][2], 103U);
  CGBPF_REQUIRE_EQ(leaf_effective[ING].size(), 2U);
  CGBPF_REQUIRE_EQ(leaf_effective[EGR].size(), 1U);
}

CGBPF_TEST(override_leaf_shadows_ancestor_chain) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // An OVERRIDE ancestor followed by an OVERRIDE leaf is a legal kernel
  // combination; the leaf still replaces the ancestor device chain outright.
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {101U});
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {999U});

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(!has_code(result, AuditCode::INVALID_FLAG_COMBINATION));
  CGBPF_REQUIRE(
      !has_code(result, AuditCode::INCOMPATIBLE_DESCENDANT_FLAG));
  CGBPF_REQUIRE_EQ(result.effective[1][DEV].size(), 1U);
  CGBPF_REQUIRE_EQ(result.effective[1][DEV][0], 999U);
  // Unrelated attach types simply inherit the root chain.
  CGBPF_REQUIRE(result.effective[1][ING].empty());
}

CGBPF_TEST(mandatory_program_override_escape_is_detected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // Host mandatory device program attached in OVERRIDE mode by mistake.
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {101U});
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_OVERRIDE, {110U});

  AuditConfig config;
  config.mandatory_prog_ids = {101U};

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::MANDATORY_PROG_OVERRIDDEN));
  CGBPF_REQUIRE_EQ(
      first_of(result, AuditCode::MANDATORY_PROG_OVERRIDDEN).prog_id, 101U);
}

CGBPF_TEST(effective_chain_over_64_is_rejected) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/tenant",
                            cgbpf::NodeRole::TENANT_PARENT));
  nodes.push_back(make_node(3U, 2U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  std::vector<std::uint32_t> root_progs;
  std::vector<std::uint32_t> tenant_progs;
  std::vector<std::uint32_t> leaf_progs;
  for (std::uint32_t i = 1U; i <= 30U; ++i) {
    root_progs.push_back(i);
  }
  for (std::uint32_t i = 31U; i <= 60U; ++i) {
    tenant_progs.push_back(i);
  }
  for (std::uint32_t i = 61U; i <= 70U; ++i) {
    leaf_progs.push_back(i);
  }
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, root_progs);
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, tenant_progs);
  nodes[2].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, leaf_progs);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(
      has_code(result, AuditCode::EFFECTIVE_PROG_LIMIT_EXCEEDED));
}

CGBPF_TEST(effective_chain_at_exactly_64_is_accepted) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  std::vector<std::uint32_t> root_progs;
  std::vector<std::uint32_t> leaf_progs;
  for (std::uint32_t i = 1U; i <= 40U; ++i) {
    root_progs.push_back(i);
  }
  for (std::uint32_t i = 41U; i <= 64U; ++i) {
    leaf_progs.push_back(i);
  }
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, root_progs);
  nodes[1].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, leaf_progs);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, AuditConfig{});
  CGBPF_REQUIRE(!has_code(result,
                          AuditCode::EFFECTIVE_PROG_LIMIT_EXCEEDED));
  CGBPF_REQUIRE_EQ(result.effective[1][DEV].size(),
                   cgbpf::BPF_CGROUP_MAX_PROGS);
}
