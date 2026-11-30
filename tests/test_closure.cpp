#include "test_helpers.hpp"

using namespace cgbpf_test;

CGBPF_TEST(empty_device_chain_is_an_escape) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // Only a network program is attached; the device chain stays empty.
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});

  AuditConfig config = baseline_config();
  config.net_programs.push_back(metadata_block_program(201U));

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
  CGBPF_REQUIRE(has_code(result, AuditCode::MANDATORY_PROG_OVERRIDDEN));
}

CGBPF_TEST(permissive_device_program_allowing_dev_mem_is_escape) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});

  // A misconfigured program that default-allows every device operation.
  DeviceProgramRules permissive;
  permissive.prog_id = 101U;
  permissive.default_allow = true;

  AuditConfig config = baseline_config();
  config.mandatory_prog_ids = {101U, 201U};
  config.device_programs.push_back(permissive);
  config.net_programs.push_back(metadata_block_program(201U));
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
}

CGBPF_TEST(explicit_dev_mem_allow_rule_is_escape) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});

  DeviceProgramRules program = deny_all_device_program(101U);
  DeviceRule dev_mem_allow;
  dev_mem_allow.type = DeviceType::CHAR;
  dev_mem_allow.major = 1;
  dev_mem_allow.minor = 1;
  dev_mem_allow.access_mask = cgbpf::DEV_PERM_READ |
                              cgbpf::DEV_PERM_WRITE;
  dev_mem_allow.allow = true;
  // The allow rule must precede the generic deny rules.
  program.rules.insert(program.rules.begin(), dev_mem_allow);

  AuditConfig config = baseline_config();
  config.mandatory_prog_ids = {101U};
  config.device_programs.push_back(program);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
}

CGBPF_TEST(and_chain_blocks_when_any_program_denies) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  // Permissive program followed by a strict default-deny program.
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U, 102U});

  DeviceProgramRules permissive;
  permissive.prog_id = 101U;
  permissive.default_allow = true;
  DeviceProgramRules strict = deny_all_device_program(102U);

  AuditConfig config = baseline_config();
  config.mandatory_prog_ids = {101U};
  config.device_programs.push_back(permissive);
  config.device_programs.push_back(strict);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(!has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
}

CGBPF_TEST(network_chain_missing_metadata_block_is_bypass) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});
  // Ingress blocks metadata, but egress carries only an allow-all program.
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});
  nodes[0].mount_points[EGR] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {302U});

  NetProgramRules allow_all;
  allow_all.prog_id = 302U;
  allow_all.default_allow = true;

  AuditConfig config = baseline_config();
  config.mandatory_prog_ids = {101U};
  config.device_programs.push_back(deny_all_device_program(101U));
  config.net_programs.push_back(metadata_block_program(201U));
  config.net_programs.push_back(allow_all);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::NET_POLICY_BYPASS));
  CGBPF_REQUIRE_EQ(first_of(result, AuditCode::NET_POLICY_BYPASS)
                       .attach_type,
                   AttachType::INET_EGRESS);
}

CGBPF_TEST(metadata_block_on_both_directions_passes) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});
  nodes[0].mount_points[EGR] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {301U});

  AuditConfig config = baseline_config();
  config.device_programs.push_back(deny_all_device_program(101U));
  config.net_programs.push_back(metadata_block_program(201U));
  config.net_programs.push_back(metadata_block_program(301U));

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(!has_code(result, AuditCode::NET_POLICY_BYPASS));
  CGBPF_REQUIRE(!has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
}

CGBPF_TEST(privileged_leaves_are_exempt_from_closure_audits) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  // Privileged infrastructure leaf with no programs attached at all.
  nodes.push_back(make_node(2U, 1U, "/infra",
                            cgbpf::NodeRole::CONTAINER_LEAF, true));

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, baseline_config());
  CGBPF_REQUIRE(!has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
  CGBPF_REQUIRE(!has_code(result, AuditCode::NET_POLICY_BYPASS));
  CGBPF_REQUIRE(!has_code(result, AuditCode::MANDATORY_PROG_OVERRIDDEN));
}

CGBPF_TEST(invalid_cidr_in_rules_is_reported) {
  NetProgramRules bad_program;
  bad_program.prog_id = 201U;
  bad_program.default_allow = true;
  NetRule bad_rule;
  bad_rule.cidr = "169.254.169/32";
  bad_rule.allow = false;
  bad_program.rules.push_back(bad_rule);

  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes[0].mount_points[ING] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {201U});

  AuditConfig config;
  config.net_programs.push_back(bad_program);
  SensitiveDestination metadata;
  metadata.cidr = "169.254.169.254/32";
  config.sensitive_destinations.push_back(metadata);

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::INVALID_RULE_FORMAT));
}

CGBPF_TEST(missing_program_rule_summary_is_reported) {
  std::vector<CgroupNode> nodes;
  nodes.push_back(make_node(1U, 1U, "/cgroup",
                            cgbpf::NodeRole::HOST_ROOT, true));
  nodes.push_back(make_node(2U, 1U, "/container",
                            cgbpf::NodeRole::CONTAINER_LEAF));
  nodes[0].mount_points[DEV] =
      make_mount(cgbpf::BPF_F_ALLOW_MULTI, {101U});

  AuditConfig config = baseline_config();
  // No DeviceProgramRules supplied for prog 101; it defaults to allow.

  Auditor auditor;
  AuditResult result = auditor.audit(nodes, config);
  CGBPF_REQUIRE(has_code(result, AuditCode::MISSING_PROGRAM_RULES));
  CGBPF_REQUIRE(has_code(result, AuditCode::DEVICE_CGROUP_ESCAPE));
}
