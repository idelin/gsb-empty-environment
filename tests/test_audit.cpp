#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "usns_audit/usns_audit.hpp"

namespace {

using usns_audit::AuditCode;
using usns_audit::AuditResult;
using usns_audit::IdInterval;
using usns_audit::IdKind;
using usns_audit::IdRange;
using usns_audit::MapEntry;
using usns_audit::NamespaceConfig;
using usns_audit::SecurityPolicy;
using usns_audit::SetgroupsMode;
using usns_audit::TenantPool;

int g_checks_run = 0;
int g_checks_failed = 0;

void check(bool condition, const std::string& message) {
  ++g_checks_run;
  if (!condition) {
    ++g_checks_failed;
    std::cerr << "FAIL: " << message << '\n';
  }
}

bool has_code(const AuditResult& result, AuditCode code) {
  return result.has_code(code);
}

MapEntry make_entry(std::uint32_t inside,
                    std::uint32_t outside,
                    std::uint32_t length) {
  return MapEntry{inside, outside, length};
}

std::optional<std::vector<MapEntry>> make_map(
    std::vector<MapEntry> entries) {
  return std::optional<std::vector<MapEntry>>(std::move(entries));
}

IdRange make_range(std::uint64_t start, std::uint64_t length) {
  return IdRange{start, length};
}

NamespaceConfig make_root() {
  NamespaceConfig ns;
  ns.id = "init_user_ns";
  ns.is_root = true;
  ns.has_cap_setgid = true;
  ns.uid_map = make_map({make_entry(0, 0, 0xFFFFFFFFu)});
  ns.gid_map = make_map({make_entry(0, 0, 0xFFFFFFFFu)});
  return ns;
}

SecurityPolicy make_default_policy() {
  SecurityPolicy policy;
  policy.protected_uid_ranges = {make_range(0, 1000)};
  policy.protected_gid_ranges = {make_range(0, 1000)};

  TenantPool tenant_a;
  tenant_a.tenant_group = "tenant-a";
  tenant_a.uid_ranges = {make_range(100000, 1000)};
  tenant_a.gid_ranges = {make_range(100000, 1000)};

  TenantPool tenant_b;
  tenant_b.tenant_group = "tenant-b";
  tenant_b.uid_ranges = {make_range(200000, 1000)};
  tenant_b.gid_ranges = {make_range(200000, 1000)};

  policy.tenant_pools = {tenant_a, tenant_b};
  return policy;
}

void test_legal_three_level_multi_tenant() {
  std::vector<NamespaceConfig> nss;
  nss.push_back(make_root());

  NamespaceConfig a1;
  a1.id = "a1";
  a1.parent_id = "init_user_ns";
  a1.has_cap_setgid = false;
  a1.setgroups = SetgroupsMode::Deny;
  a1.creator_egid = 100000;
  a1.tenant_group = "tenant-a";
  a1.uid_map = make_map({make_entry(0, 100000, 500)});
  a1.gid_map = make_map({make_entry(100000, 100000, 1)});
  nss.push_back(a1);

  NamespaceConfig a2;
  a2.id = "a2";
  a2.parent_id = "a1";
  a2.has_cap_setgid = false;
  a2.setgroups = SetgroupsMode::Deny;
  a2.creator_egid = 100000;
  a2.tenant_group = "tenant-a";
  a2.uid_map = make_map({make_entry(0, 0, 100)});
  a2.gid_map = make_map({make_entry(100000, 100000, 1)});
  nss.push_back(a2);

  NamespaceConfig b1;
  b1.id = "b1";
  b1.parent_id = "init_user_ns";
  b1.has_cap_setgid = false;
  b1.setgroups = SetgroupsMode::Deny;
  b1.creator_egid = 200000;
  b1.tenant_group = "tenant-b";
  b1.uid_map = make_map({make_entry(0, 200000, 500)});
  b1.gid_map = make_map({make_entry(200000, 200000, 1)});
  nss.push_back(b1);

  NamespaceConfig b2;
  b2.id = "b2";
  b2.parent_id = "b1";
  b2.has_cap_setgid = false;
  b2.setgroups = SetgroupsMode::Deny;
  b2.creator_egid = 200000;
  b2.tenant_group = "tenant-b";
  b2.uid_map = make_map({make_entry(0, 0, 200)});
  b2.gid_map = make_map({make_entry(200000, 200000, 1)});
  nss.push_back(b2);

  const AuditResult result =
      usns_audit::audit_snapshot(nss, make_default_policy());
  check(result.ok(), "legal 3-level multi-tenant snapshot must pass");

  usns_audit::IdResolver resolver(nss);
  const std::vector<IdInterval> a2_host =
      resolver.resolve_to_host("a2", IdKind::Uid);
  check(a2_host.size() == 1 && a2_host[0].start == 100000 &&
            a2_host[0].length == 100,
        "a2 inside 0..100 must resolve to host 100000..100100");
  const std::vector<IdInterval> b2_host =
      resolver.resolve_to_host("b2", IdKind::Uid);
  check(b2_host.size() == 1 && b2_host[0].start == 200000 &&
            b2_host[0].length == 200,
        "b2 inside 0..200 must resolve to host 200000..200200");
}

void test_inside_wrap_and_invalid_id() {
  AuditResult wrap = usns_audit::validate_map_table(
      {make_entry(0xFFFFFFF0u, 100, 32)}, IdKind::Uid, "ns");
  check(has_code(wrap, AuditCode::InsideWrapAround),
        "inside_id+length 32-bit wrap must be rejected");
  check(has_code(wrap, AuditCode::InvalidIdCovered),
        "interval covering INVALID_UID 0xFFFFFFFF must be rejected");

  AuditResult outside_wrap = usns_audit::validate_map_table(
      {make_entry(0, 0xFFFFFFF0u, 40)}, IdKind::Gid, "ns");
  check(has_code(outside_wrap, AuditCode::OutsideWrapAround),
        "outside_id+length 32-bit wrap must be rejected");
  check(has_code(outside_wrap, AuditCode::InvalidIdCovered),
        "outside interval covering INVALID_GID must be rejected");

  AuditResult exact_invalid = usns_audit::validate_map_table(
      {make_entry(0xFFFFFFFFu, 1, 1)}, IdKind::Uid, "ns");
  check(has_code(exact_invalid, AuditCode::InvalidIdCovered),
        "a mapping starting exactly at 0xFFFFFFFF must be rejected");
}

void test_outside_self_overlap() {
  AuditResult result = usns_audit::validate_map_table(
      {make_entry(0, 1000, 100), make_entry(200, 1050, 100)},
      IdKind::Uid, "ns");
  check(has_code(result, AuditCode::OutsideOverlap),
        "overlapping outside ranges must break injectivity");

  AuditResult inside_overlap = usns_audit::validate_map_table(
      {make_entry(0, 5000, 100), make_entry(50, 6000, 100)},
      IdKind::Uid, "ns");
  check(has_code(inside_overlap, AuditCode::InsideOverlap),
        "overlapping inside ranges must be rejected");

  AuditResult adjacent = usns_audit::validate_map_table(
      {make_entry(0, 100, 50), make_entry(50, 200, 50)},
      IdKind::Uid, "ns");
  check(adjacent.ok(),
        "back-to-back half-open intervals must remain disjoint");
}

void test_parent_unmapped_id() {
  std::vector<NamespaceConfig> nss;
  nss.push_back(make_root());

  NamespaceConfig parent;
  parent.id = "p";
  parent.parent_id = "init_user_ns";
  parent.has_cap_setgid = true;
  parent.uid_map = make_map({make_entry(0, 100000, 100)});
  parent.gid_map = make_map({make_entry(0, 100000, 100)});
  nss.push_back(parent);

  NamespaceConfig child;
  child.id = "c";
  child.parent_id = "p";
  child.has_cap_setgid = true;
  child.uid_map = make_map({make_entry(0, 500, 10)});
  child.gid_map = make_map({make_entry(0, 0, 10)});
  nss.push_back(child);

  const AuditResult result =
      usns_audit::audit_snapshot(nss, make_default_policy());
  check(has_code(result, AuditCode::ParentCoverageViolation),
        "child outside ids absent from parent inside union must be rejected");
}

void test_unprivileged_setgroups() {
  std::vector<NamespaceConfig> nss;
  nss.push_back(make_root());

  NamespaceConfig ns;
  ns.id = "u";
  ns.parent_id = "init_user_ns";
  ns.has_cap_setgid = false;
  ns.setgroups = SetgroupsMode::Unspecified;
  ns.creator_egid = 100000;
  ns.tenant_group = "tenant-a";
  ns.uid_map = make_map({make_entry(0, 100000, 10)});
  ns.gid_map = make_map({make_entry(100000, 100000, 1)});
  nss.push_back(ns);

  const AuditResult result =
      usns_audit::audit_snapshot(nss, make_default_policy());
  check(has_code(result, AuditCode::SetgroupsRequired),
        "unprivileged gid_map without setgroups=deny must be rejected");

  ns.setgroups = SetgroupsMode::Deny;
  ns.gid_map = make_map({make_entry(0, 100000, 10)});
  nss.back() = ns;
  const AuditResult restricted =
      usns_audit::audit_snapshot(nss, make_default_policy());
  check(has_code(restricted, AuditCode::UnprivilegedGidRestriction),
        "unprivileged gid_map may only map the creator egid onto itself");
}

void test_deep_uid_zero_leak() {
  std::vector<NamespaceConfig> nss;
  nss.push_back(make_root());

  NamespaceConfig a1;
  a1.id = "a1";
  a1.parent_id = "init_user_ns";
  a1.has_cap_setgid = true;
  a1.tenant_group = "tenant-a";
  a1.uid_map =
      make_map({make_entry(0, 0, 200), make_entry(1000, 100000, 100)});
  a1.gid_map = make_map({make_entry(0, 100000, 100)});
  nss.push_back(a1);

  NamespaceConfig a2;
  a2.id = "a2";
  a2.parent_id = "a1";
  a2.has_cap_setgid = true;
  a2.tenant_group = "tenant-a";
  a2.uid_map = make_map({make_entry(0, 0, 10)});
  a2.gid_map = make_map({make_entry(0, 0, 10)});
  nss.push_back(a2);

  NamespaceConfig a3;
  a3.id = "a3";
  a3.parent_id = "a2";
  a3.has_cap_setgid = true;
  a3.tenant_group = "tenant-a";
  a3.uid_map = make_map({make_entry(0, 0, 1)});
  a3.gid_map = make_map({make_entry(0, 0, 1)});
  nss.push_back(a3);

  usns_audit::IdResolver resolver(nss);
  const std::vector<IdInterval> host =
      resolver.resolve_to_host("a3", IdKind::Uid);
  check(host.size() == 1 && host[0].start == 0 && host[0].length == 1,
        "three-level projection must reach host uid 0");

  const AuditResult result =
      usns_audit::audit_snapshot(nss, make_default_policy());
  check(has_code(result, AuditCode::ProtectedHostIdLeak),
        "hidden 3-level mapping back to host uid 0 must be blocked");
  check(has_code(result, AuditCode::TenantPoolViolation),
        "host uid 0 also escapes the tenant-a authorized pool");
}

void test_cross_tenant_subuid_overlap() {
  std::vector<NamespaceConfig> nss;
  nss.push_back(make_root());

  NamespaceConfig a1;
  a1.id = "a1";
  a1.parent_id = "init_user_ns";
  a1.has_cap_setgid = true;
  a1.tenant_group = "tenant-a";
  a1.uid_map = make_map({make_entry(0, 100000, 500)});
  a1.gid_map = make_map({make_entry(0, 100000, 500)});
  nss.push_back(a1);

  NamespaceConfig b1;
  b1.id = "b1";
  b1.parent_id = "init_user_ns";
  b1.has_cap_setgid = true;
  b1.tenant_group = "tenant-b";
  b1.uid_map = make_map({make_entry(0, 100200, 500)});
  b1.gid_map = make_map({make_entry(0, 200000, 500)});
  nss.push_back(b1);

  SecurityPolicy policy;
  policy.protected_uid_ranges = {make_range(0, 1000)};
  policy.protected_gid_ranges = {make_range(0, 1000)};
  TenantPool pool_a;
  pool_a.tenant_group = "tenant-a";
  pool_a.uid_ranges = {make_range(100000, 1000)};
  pool_a.gid_ranges = {make_range(100000, 1000)};
  TenantPool pool_b;
  pool_b.tenant_group = "tenant-b";
  pool_b.uid_ranges = {make_range(100200, 1000)};
  pool_b.gid_ranges = {make_range(200000, 1000)};
  policy.tenant_pools = {pool_a, pool_b};

  const AuditResult result = usns_audit::audit_snapshot(nss, policy);
  check(has_code(result, AuditCode::CrossTenantOverlap),
        "overlapping host subuid ranges of two tenants must be blocked");
}

void test_structural_and_size_guards() {
  std::vector<MapEntry> too_many;
  for (std::uint32_t i = 0; i < 341; ++i) {
    too_many.push_back(
        make_entry(i * 2, static_cast<std::uint32_t>(100000u + i * 2), 1));
  }
  const AuditResult oversized =
      usns_audit::validate_map_table(too_many, IdKind::Uid, "ns");
  check(has_code(oversized, AuditCode::TooManyEntries),
        "more than 340 entries must be rejected");

  const AuditResult empty =
      usns_audit::validate_map_table({}, IdKind::Uid, "ns");
  check(has_code(empty, AuditCode::EmptyMap),
        "empty map tables must be rejected");

  const AuditResult zero_length = usns_audit::validate_map_table(
      {make_entry(0, 100, 0)}, IdKind::Uid, "ns");
  check(has_code(zero_length, AuditCode::ZeroLength),
        "zero-length entries must be rejected");

  std::vector<NamespaceConfig> dangling;
  dangling.push_back(make_root());
  NamespaceConfig orphan;
  orphan.id = "orphan";
  orphan.parent_id = "missing";
  orphan.has_cap_setgid = true;
  orphan.uid_map = make_map({make_entry(0, 100000, 1)});
  orphan.gid_map = make_map({make_entry(0, 100000, 1)});
  dangling.push_back(orphan);
  const AuditResult dangling_result =
      usns_audit::audit_snapshot(dangling, make_default_policy());
  check(has_code(dangling_result, AuditCode::DanglingParent),
        "dangling parent references must be rejected");

  std::vector<NamespaceConfig> deep;
  deep.push_back(make_root());
  for (unsigned i = 1; i <= 33; ++i) {
    NamespaceConfig level;
    level.id = "ns" + std::to_string(i);
    level.parent_id = i == 1 ? "init_user_ns" : "ns" + std::to_string(i - 1);
    level.has_cap_setgid = true;
    level.uid_map = make_map({make_entry(0, 0, 10)});
    level.gid_map = make_map({make_entry(0, 0, 10)});
    deep.push_back(level);
  }
  const AuditResult deep_result =
      usns_audit::audit_snapshot(deep, make_default_policy());
  check(has_code(deep_result, AuditCode::DepthExceeded),
        "nesting deeper than 32 levels must be rejected");

  std::vector<NamespaceConfig> at_limit;
  at_limit.push_back(make_root());
  for (unsigned i = 1; i <= 32; ++i) {
    NamespaceConfig level;
    level.id = "ns" + std::to_string(i);
    level.parent_id =
        i == 1 ? "init_user_ns" : "ns" + std::to_string(i - 1);
    level.has_cap_setgid = true;
    level.uid_map = make_map({make_entry(0, 0, 10)});
    level.gid_map = make_map({make_entry(0, 0, 10)});
    at_limit.push_back(level);
  }
  SecurityPolicy lenient = make_default_policy();
  lenient.protected_uid_ranges.clear();
  lenient.protected_gid_ranges.clear();
  lenient.tenant_pools.clear();
  const AuditResult at_limit_result =
      usns_audit::audit_snapshot(at_limit, lenient);
  check(!has_code(at_limit_result, AuditCode::DepthExceeded) &&
            !has_code(at_limit_result, AuditCode::ParentCycle),
        "exactly 32 nesting levels must be accepted");
}

void test_cycle_and_text_parser() {
  std::vector<NamespaceConfig> cyclic;
  NamespaceConfig x;
  x.id = "x";
  x.parent_id = "y";
  x.has_cap_setgid = true;
  x.uid_map = make_map({make_entry(0, 100000, 1)});
  x.gid_map = make_map({make_entry(0, 100000, 1)});
  NamespaceConfig y;
  y.id = "y";
  y.parent_id = "x";
  y.has_cap_setgid = true;
  y.uid_map = make_map({make_entry(0, 0, 1)});
  y.gid_map = make_map({make_entry(0, 0, 1)});
  cyclic = {x, y};

  const AuditResult cycle_result =
      usns_audit::validate_namespace_tree(cyclic);
  check(has_code(cycle_result, AuditCode::ParentCycle) ||
            has_code(cycle_result, AuditCode::NoRoot),
        "parent cycles without a root must be rejected");

  std::vector<NamespaceConfig> rooted_cycle;
  rooted_cycle.push_back(make_root());
  NamespaceConfig cx;
  cx.id = "cx";
  cx.parent_id = "cy";
  cx.has_cap_setgid = true;
  cx.uid_map = make_map({make_entry(0, 100000, 1)});
  cx.gid_map = make_map({make_entry(0, 100000, 1)});
  NamespaceConfig cy;
  cy.id = "cy";
  cy.parent_id = "cx";
  cy.has_cap_setgid = true;
  cy.uid_map = make_map({make_entry(0, 100000, 1)});
  cy.gid_map = make_map({make_entry(0, 100000, 1)});
  rooted_cycle.push_back(cx);
  rooted_cycle.push_back(cy);
  const AuditResult rooted_cycle_result =
      usns_audit::validate_namespace_tree(rooted_cycle);
  check(has_code(rooted_cycle_result, AuditCode::ParentCycle) ||
            has_code(rooted_cycle_result, AuditCode::DanglingParent),
        "a cycle detached from the root must be rejected");

  std::vector<MapEntry> parsed;
  const AuditResult parse_result = usns_audit::parse_map_text(
      "0 100000 10\n\nbad line\n10 200000 5\n", parsed);
  check(has_code(parse_result, AuditCode::SyntaxError),
        "malformed map lines must produce a syntax error");
  check(parsed.size() == 2 && parsed[0].inside_id == 0 &&
            parsed[0].length == 10 && parsed[1].outside_id == 200000,
        "valid map lines must still be parsed around malformed ones");
}

}  // namespace

int main() {
  test_legal_three_level_multi_tenant();
  test_inside_wrap_and_invalid_id();
  test_outside_self_overlap();
  test_parent_unmapped_id();
  test_unprivileged_setgroups();
  test_deep_uid_zero_leak();
  test_cross_tenant_subuid_overlap();
  test_structural_and_size_guards();
  test_cycle_and_text_parser();

  std::cout << "checks: " << g_checks_run
            << ", failures: " << g_checks_failed << '\n';
  if (g_checks_failed != 0) {
    return 1;
  }
  std::cout << "all usns_audit tests passed\n";
  return 0;
}
