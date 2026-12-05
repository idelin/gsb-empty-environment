#include "gsb/jail_tree.hpp"

#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

using namespace gsb::jail;

namespace {

int g_checks = 0;
int g_failures = 0;

void report_check(bool condition, const char* expression,
                  const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "CHECK FAILED " << file << ':' << line << " ["
              << expression << "]\n";
  }
}

#define CHECK(expression) \
  report_check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

void expect_error(const std::error_code& error, int expected_errno,
                  const char* expression, const char* file, int line) {
  ++g_checks;
  if (!error || error.value() != expected_errno) {
    ++g_failures;
    std::cerr << "ERROR CHECK FAILED " << file << ':' << line << " ["
              << expression << "]: expected errno " << expected_errno
              << ", got " << error.value() << " (" << error.message()
              << ")\n";
  }
}

#define CHECK_ERROR(expression, expected_errno) \
  expect_error((expression), (expected_errno), #expression, __FILE__, __LINE__)

#define CHECK_OK(expression)                                     \
  do {                                                           \
    std::error_code check_error_code = (expression);             \
    report_check(!check_error_code, #expression, __FILE__,        \
                 __LINE__);                                      \
    if (check_error_code) {                                      \
      std::cerr << "  error: " << check_error_code.message()    \
                << " (" << check_error_code.value() << ")\n";    \
    }                                                            \
  } while (false)

AllowMask allow_mask(std::initializer_list<AllowBit> bits) {
  AllowMask result = 0;
  for (AllowBit bit : bits) {
    result |= static_cast<AllowMask>(bit);
  }
  return result;
}

Jid create_or_fail(JailTree& tree, Jid parent, std::string path,
                   int securelevel, AllowMask allow,
                   std::uint64_t children_max,
                   std::optional<Jid> explicit_jid = std::nullopt) {
  CreateJailRequest request;
  request.jid = explicit_jid;
  request.parent_jid = parent;
  request.pr_path = std::move(path);
  request.pr_securelevel = securelevel;
  request.pr_allow = allow;
  request.children_max = children_max;
  Jid jid = -1;
  const std::error_code error = tree.create_jail(request, jid);
  if (error) {
    std::cerr << "setup create_jail failed: " << error.message() << '\n';
    return -1;
  }
  return jid;
}

void test_root_and_path_normalization() {
  JailTree tree;
  const auto root = tree.prison(kRootJid);
  CHECK(root.has_value());
  CHECK(root->jid == 0);
  CHECK(root->parent_jid == 0);
  CHECK(root->pr_path == "/");
  CHECK(root->children.max == kUnlimitedChildren);
  CHECK(root->children.cur == 0);
  CHECK(root->pr_securelevel == 0);
  CHECK(root->pr_allow == kAllAllowBits);
  CHECK(tree.prison_check(0, 0));
  CHECK(tree.effective_allow(0) == kAllAllowBits);
  CHECK(tree.effective_securelevel(0) == 0);

  CHECK(normalize_lexical_path("//jails//a/./b/../c") == "/jails/a/c");
  CHECK(normalize_lexical_path("/") == "/");
  CHECK(normalize_lexical_path("../../etc") == "../../etc");
  CHECK(is_path_within("/jails/a", "/jails/a/file"));
  CHECK(is_path_within("/jails/a", "/jails/a"));
  CHECK(!is_path_within("/jails/a", "/jails/a2/file"));
  CHECK(!is_path_within("/jails/a", "/etc/passwd"));
}

void test_ancestor_chain_quota_and_rollback() {
  JailTree tree;

  const Jid a = create_or_fail(tree, 0, "/jails/quota-a", 0,
                               kAllAllowBits, 1, 101);
  CHECK(a == 101);
  CHECK(tree.prison(0)->children.cur == 1);
  CHECK(tree.prison(a)->children.cur == 0);

  const Jid b = create_or_fail(tree, a, "/jails/quota-a/b", 0,
                               kAllAllowBits, 10, 102);
  CHECK(b == 102);
  CHECK(tree.prison(a)->children.cur == 1);
  CHECK(tree.prison(b)->children.cur == 0);
  CHECK(tree.prison(0)->children.cur == 2);

  Jid rejected_c = -1;
  CreateJailRequest c_request;
  c_request.jid = 103;
  c_request.parent_jid = b;
  c_request.pr_path = "/jails/quota-a/b/c";
  c_request.pr_allow = kAllAllowBits;
  c_request.children_max = 10;
  CHECK_ERROR(tree.create_jail(c_request, rejected_c), EDQUOT);
  CHECK(rejected_c == -1);
  CHECK(!tree.exists(103));
  CHECK(tree.prison(a)->children.cur == 1);
  CHECK(tree.prison(b)->children.cur == 0);
  CHECK(tree.prison(0)->children.cur == 2);

  const Jid zero_quota =
      create_or_fail(tree, 0, "/jails/zero-max", 0, kAllAllowBits, 0, 104);
  CHECK(zero_quota == 104);
  Jid rejected_child = -1;
  CreateJailRequest zero_child_request;
  zero_child_request.jid = 105;
  zero_child_request.parent_jid = zero_quota;
  zero_child_request.pr_path = "/jails/zero-max/kid";
  zero_child_request.pr_allow = kAllAllowBits;
  CHECK_ERROR(tree.create_jail(zero_child_request, rejected_child), EDQUOT);
  CHECK(tree.prison(zero_quota)->children.cur == 0);

  CHECK_OK(tree.destroy_jail(b));
  CHECK(!tree.exists(b));
  CHECK(tree.prison(a)->children.cur == 0);
  CHECK(tree.prison(0)->children.cur == 2);

  const Jid b_replacement =
      create_or_fail(tree, a, "/jails/quota-a/b2", 0, kAllAllowBits, 1, 106);
  CHECK(b_replacement == 106);
  CHECK(tree.prison(a)->children.cur == 1);
  CHECK(tree.prison(0)->children.cur == 3);
  CHECK_OK(tree.destroy_jail(b_replacement));
  CHECK(tree.prison(a)->children.cur == 0);
  CHECK(tree.prison(0)->children.cur == 2);

  CHECK_OK(tree.register_process(9001, zero_quota));
  CHECK_ERROR(tree.destroy_jail(zero_quota), EBUSY);
  CHECK(tree.process_count(zero_quota) == 1);
  CHECK_OK(tree.unregister_process(9001));
  CHECK_OK(tree.destroy_jail(zero_quota));
  CHECK(tree.prison(0)->children.cur == 1);

  CHECK_OK(tree.destroy_jail(a));
  CHECK(tree.prison(0)->children.cur == 0);
  CHECK_ERROR(tree.destroy_jail(0), EPERM);
  CHECK_ERROR(tree.destroy_jail(9999), ENOENT);
}

void test_destruction_requires_leaf_and_no_processes() {
  JailTree tree;
  const Jid parent =
      create_or_fail(tree, 0, "/jails/parent", 0, kAllAllowBits, 10, 201);
  const Jid child =
      create_or_fail(tree, parent, "/jails/parent/child", 0,
                     kAllAllowBits, 10, 202);
  CHECK(parent == 201);
  CHECK(child == 202);

  CHECK_ERROR(tree.destroy_jail(parent), EBUSY);
  CHECK_OK(tree.register_process(7001, child));
  CHECK_ERROR(tree.destroy_jail(child), EBUSY);
  CHECK_OK(tree.unregister_process(7001));
  CHECK_OK(tree.destroy_jail(child));
  CHECK_OK(tree.destroy_jail(parent));
  CHECK(tree.jids().size() == 1);
  CHECK(tree.jids().front() == 0);
}

void test_allow_subset_dependency_and_cascade_revoke() {
  JailTree tree;
  const AllowMask parent_allow = allow_mask({
      AllowBit::set_hostname, AllowBit::sysvipc, AllowBit::mount,
      AllowBit::mount_devfs});
  const Jid parent = create_or_fail(tree, 0, "/jails/allow-parent", 0,
                                    parent_allow, 100, 301);
  CHECK(parent == 301);

  Jid outside_child = -1;
  CreateJailRequest outside_request;
  outside_request.jid = 302;
  outside_request.parent_jid = parent;
  outside_request.pr_path = "/jails/allow-parent/outside";
  outside_request.pr_allow = static_cast<AllowMask>(AllowBit::raw_sockets);
  CHECK_ERROR(tree.create_jail(outside_request, outside_child), EPERM);
  CHECK(!tree.exists(302));

  Jid dependency_child = -1;
  CreateJailRequest dependency_request;
  dependency_request.jid = 303;
  dependency_request.parent_jid = 0;
  dependency_request.pr_path = "/jails/dependency";
  dependency_request.pr_allow =
      static_cast<AllowMask>(AllowBit::mount_devfs);
  CHECK_ERROR(tree.create_jail(dependency_request, dependency_child), EPERM);
  CHECK(!tree.exists(303));

  Jid parent_dependency_child = -1;
  CreateJailRequest parent_dependency_request;
  parent_dependency_request.jid = 304;
  parent_dependency_request.parent_jid = parent;
  parent_dependency_request.pr_path = "/jails/allow-parent/no-mount-sub";
  parent_dependency_request.pr_allow =
      static_cast<AllowMask>(AllowBit::mount_nullfs);
  CHECK_ERROR(tree.create_jail(parent_dependency_request,
                               parent_dependency_child),
              EPERM);
  CHECK(!tree.exists(304));

  const AllowMask child_allow = allow_mask(
      {AllowBit::set_hostname, AllowBit::mount, AllowBit::mount_devfs});
  const Jid child = create_or_fail(tree, parent,
                                   "/jails/allow-parent/child", 0,
                                   child_allow, 10, 305);
  CHECK(child == 305);
  const Jid grandchild = create_or_fail(
      tree, child, "/jails/allow-parent/child/grand", 0,
      allow_mask({AllowBit::mount, AllowBit::mount_devfs}), 0, 306);
  CHECK(grandchild == 306);
  CHECK(tree.is_allowed(child, AllowBit::mount_devfs));
  CHECK(tree.is_allowed(grandchild, AllowBit::mount_devfs));
  CHECK(tree.effective_allow(child) == child_allow);

  const AllowMask revoked_parent_allow = allow_mask(
      {AllowBit::set_hostname, AllowBit::sysvipc, AllowBit::mount});
  CHECK_OK(tree.update_jail(
      parent, UpdateJailRequest{.pr_allow = revoked_parent_allow}));
  CHECK(!has_allow(tree.prison(parent)->pr_allow,
                   AllowBit::mount_devfs));
  CHECK(!tree.is_allowed(child, AllowBit::mount_devfs));
  CHECK(!tree.is_allowed(grandchild, AllowBit::mount_devfs));
  CHECK(tree.is_allowed(child, AllowBit::mount));
  CHECK(tree.is_allowed(grandchild, AllowBit::mount));
  CHECK(tree.is_allowed(child, AllowBit::set_hostname));
  CHECK(has_allow(tree.prison(child)->pr_allow,
                  AllowBit::mount_devfs));

  const AllowMask adding_outside = allow_mask(
      {AllowBit::set_hostname, AllowBit::mount, AllowBit::mount_devfs,
       AllowBit::raw_sockets});
  CHECK_ERROR(
      tree.update_jail(child, UpdateJailRequest{.pr_allow = adding_outside}),
      EPERM);
  CHECK(tree.prison(child)->pr_allow == child_allow);

  CHECK_ERROR(tree.update_jail(
                  child, UpdateJailRequest{.pr_allow = child_allow}),
              EPERM);

  const AllowMask legitimate_update = allow_mask(
      {AllowBit::set_hostname, AllowBit::sysvipc, AllowBit::mount});
  CHECK_OK(tree.update_jail(
      child, UpdateJailRequest{.pr_allow = legitimate_update}));
  CHECK(tree.is_allowed(child, AllowBit::sysvipc));
  CHECK(tree.effective_allow(child) == legitimate_update);

  Jid unknown_child = -1;
  CreateJailRequest unknown_request;
  unknown_request.jid = 307;
  unknown_request.parent_jid = 0;
  unknown_request.pr_path = "/jails/unknown-bit";
  unknown_request.pr_allow = 1ULL << 63;
  CHECK_ERROR(tree.create_jail(unknown_request, unknown_child), EINVAL);
  CHECK_ERROR(tree.update_jail(
                  child, UpdateJailRequest{.pr_allow = 1ULL << 62}),
              EINVAL);
}

void test_root_revoke_cascades_to_entire_subtree() {
  JailTree tree;
  const Jid child =
      create_or_fail(tree, 0, "/jails/root-cascade-child", 0,
                      kAllAllowBits, 10);
  const Jid grandchild =
      create_or_fail(tree, child, "/jails/root-cascade-child/grand", 0,
                      kAllAllowBits, 10);
  const AllowMask root_without_mlock =
      kAllAllowBits & ~static_cast<AllowMask>(AllowBit::mlock);
  CHECK_OK(tree.update_jail(
      0, UpdateJailRequest{.pr_allow = root_without_mlock}));
  CHECK(!tree.is_allowed(child, AllowBit::mlock));
  CHECK(!tree.is_allowed(grandchild, AllowBit::mlock));
  CHECK(tree.is_allowed(child, AllowBit::reserved_ports));
  CHECK(tree.is_allowed(grandchild, AllowBit::mount));
}

void test_all_declared_allow_bits_are_supported() {
  const AllowBit declared_bits[] = {
      AllowBit::set_hostname,     AllowBit::sysvipc,
      AllowBit::raw_sockets,      AllowBit::chflags,
      AllowBit::mount,            AllowBit::mount_devfs,
      AllowBit::mount_nullfs,     AllowBit::quotas,
      AllowBit::mlock,            AllowBit::reserved_ports,
  };

  AllowMask enumerated_mask = 0;
  for (AllowBit bit : declared_bits) {
    enumerated_mask |= static_cast<AllowMask>(bit);
  }
  CHECK(enumerated_mask == kAllAllowBits);

  JailTree tree;
  const Jid jail = create_or_fail(tree, 0, "/jails/all-allow-bits", 0,
                                  kAllAllowBits, 1);
  CHECK(jail >= 0);
  for (AllowBit bit : declared_bits) {
    CHECK(tree.is_allowed(jail, bit));
  }
}

void test_securelevel_monotonicity_and_parent_floor() {
  JailTree tree;
  CHECK_ERROR(tree.change_securelevel(0, 4, 0), EINVAL);
  CHECK_ERROR(tree.change_securelevel(0, -2, 0), EINVAL);

  const Jid parent =
      create_or_fail(tree, 0, "/jails/sec-parent", 1, kAllAllowBits, 10);
  CHECK(parent >= 0);

  Jid lower_child = -1;
  CreateJailRequest lower_request;
  lower_request.parent_jid = parent;
  lower_request.pr_path = "/jails/sec-parent/lower";
  lower_request.pr_securelevel = 0;
  lower_request.pr_allow = kAllAllowBits;
  CHECK_ERROR(tree.create_jail(lower_request, lower_child), EPERM);
  CHECK(lower_child == -1);

  const Jid child = create_or_fail(tree, parent,
                                   "/jails/sec-parent/equal", 1,
                                   kAllAllowBits, 10);
  CHECK(child >= 0);
  CHECK_OK(tree.change_securelevel(child, 1, 0));
  CHECK_ERROR(tree.change_securelevel(child, 0, 0), EPERM);
  CHECK_ERROR(tree.change_securelevel(parent, 0, 0), EPERM);
  CHECK(tree.prison(parent)->pr_securelevel == 1);

  CHECK_OK(tree.change_securelevel(parent, 2, 0));
  CHECK(tree.prison(parent)->pr_securelevel == 2);
  CHECK(tree.effective_securelevel(child) == 2);
  CHECK(tree.prison(child)->pr_securelevel == 1);

  CHECK_ERROR(tree.change_securelevel(child, 1, 0), EPERM);
  CHECK_OK(tree.change_securelevel(child, 2, 0));
  CHECK_ERROR(tree.change_securelevel(child, 1, 0), EPERM);
  CHECK_OK(tree.change_securelevel(child, 3, 0));
  CHECK_ERROR(tree.change_securelevel(child, 4, 0), EINVAL);
  CHECK(tree.prison(child)->pr_securelevel == 3);

  Jid floor_child = -1;
  CreateJailRequest floor_request;
  floor_request.parent_jid = parent;
  floor_request.pr_path = "/jails/sec-parent/floor";
  floor_request.pr_securelevel = 1;
  floor_request.pr_allow = kAllAllowBits;
  CHECK_ERROR(tree.create_jail(floor_request, floor_child), EPERM);
  const Jid acceptable_child = create_or_fail(
      tree, parent, "/jails/sec-parent/at-floor", 2, kAllAllowBits, 10);
  CHECK(acceptable_child >= 0);
}

void test_securelevel_behavior_gates() {
  JailTree tree;
  const Jid jail = create_or_fail(tree, 0, "/jails/gates", 0,
                                   kAllAllowBits, 10);
  CHECK(jail >= 0);

  CHECK(!JailTree::immutable_flag_clear_blocked(0, kSfImmutable, 0));
  CHECK(!JailTree::immutable_flag_clear_blocked(-1, kSfAppend, 0));
  CHECK_OK(tree.check_clear_immutable_flags(jail, kSfImmutable, 0));
  CHECK_OK(tree.check_clear_immutable_flags(jail, kSfAppend, 0));
  CHECK_OK(tree.check_bare_device_write(jail));
  CHECK_OK(tree.check_mount(jail, AllowBit::mount_devfs));
  CHECK_OK(tree.check_unmount(jail));
  CHECK_OK(tree.check_firewall_change(jail));

  CHECK_OK(tree.change_securelevel(jail, 1, 0));
  CHECK_ERROR(tree.check_clear_immutable_flags(jail, kSfImmutable, 0),
              EPERM);
  CHECK_ERROR(tree.check_clear_immutable_flags(jail, kSfAppend, 0), EPERM);
  CHECK_OK(tree.check_clear_immutable_flags(jail, kSfImmutable,
                                            kSfImmutable));
  CHECK_OK(tree.check_clear_immutable_flags(jail, kSfArchived, 0));
  CHECK_ERROR(tree.check_bare_device_write(jail), EPERM);
  CHECK_OK(tree.check_mount(jail, AllowBit::mount_devfs));
  CHECK_OK(tree.check_unmount(jail));
  CHECK_OK(tree.check_firewall_change(jail));

  CHECK_OK(tree.change_securelevel(jail, 2, 0));
  CHECK_ERROR(tree.check_mount(jail, AllowBit::mount_devfs), EPERM);
  CHECK_ERROR(tree.check_unmount(jail), EPERM);
  CHECK_OK(tree.check_firewall_change(jail));

  CHECK_OK(tree.change_securelevel(jail, 3, 0));
  CHECK_ERROR(tree.check_firewall_change(jail), EPERM);
  CHECK_ERROR(tree.check_bare_device_write(jail), EPERM);
  CHECK_ERROR(tree.check_mount(jail), EPERM);
}

void test_capability_gates_are_independent_of_securelevel() {
  JailTree tree;
  const Jid no_mount = create_or_fail(
      tree, 0, "/jails/no-mount", 0,
      allow_mask({AllowBit::set_hostname}), 10);
  CHECK(no_mount >= 0);
  CHECK_ERROR(tree.check_mount(no_mount), EPERM);
  CHECK_ERROR(tree.check_unmount(no_mount), EPERM);

  const Jid mount_only = create_or_fail(
      tree, 0, "/jails/mount-only", 0, allow_mask({AllowBit::mount}), 10);
  CHECK(mount_only >= 0);
  CHECK_OK(tree.check_mount(mount_only, AllowBit::mount));
  CHECK_ERROR(tree.check_mount(mount_only, AllowBit::mount_devfs), EPERM);
  CHECK_ERROR(tree.check_mount(mount_only, AllowBit::mount_nullfs), EPERM);
  CHECK_OK(tree.check_unmount(mount_only));
}

void test_root_securelevel_cascade_gates_descendants() {
  JailTree tree;
  const Jid child = create_or_fail(tree, 0, "/jails/sec-root-child", 0,
                                   kAllAllowBits, 10);
  CHECK(child >= 0);
  CHECK_OK(tree.change_securelevel(0, 3, 0));
  CHECK(tree.effective_securelevel(child) == 3);
  CHECK_ERROR(tree.check_firewall_change(child), EPERM);
  CHECK_ERROR(tree.check_bare_device_write(child), EPERM);
}

void test_prison_check_tree_signal_ptrace_and_visibility() {
  JailTree tree;
  const Jid a = create_or_fail(tree, 0, "/tree/a", 0, kAllAllowBits, 100,
                               10);
  const Jid b = create_or_fail(tree, a, "/tree/a/b", 0, kAllAllowBits, 100,
                               11);
  const Jid c = create_or_fail(tree, b, "/tree/a/b/c", 0, kAllAllowBits, 100,
                               12);
  const Jid sibling = create_or_fail(tree, 0, "/tree/s", 0, kAllAllowBits,
                                     100, 13);
  CHECK(a == 10);
  CHECK(b == 11);
  CHECK(c == 12);
  CHECK(sibling == 13);

  struct Pair {
    Jid credential;
    Jid target;
    bool allowed;
  };
  const Pair pairs[] = {
      {0, 0, true},       {0, a, true},        {0, b, true},
      {0, c, true},       {0, sibling, true}, {a, a, true},
      {a, b, true},       {a, c, true},        {a, 0, false},
      {a, sibling, false},{b, b, true},        {b, c, true},
      {b, a, false},      {b, 0, false},        {b, sibling, false},
      {c, c, true},       {c, b, false},       {c, a, false},
      {c, 0, false},      {c, sibling, false}, {sibling, sibling, true},
      {sibling, 0, false},{sibling, a, false},  {sibling, b, false},
      {sibling, c, false},{999, a, false},      {a, 999, false},
  };
  for (const Pair& pair : pairs) {
    CHECK(tree.prison_check(pair.credential, pair.target) == pair.allowed);
  }

  CHECK_OK(tree.check_signal(a, c));
  CHECK_OK(tree.check_ptrace(a, b));
  CHECK_ERROR(tree.check_signal(b, a), EPERM);
  CHECK_ERROR(tree.check_ptrace(c, b), EPERM);
  CHECK_ERROR(tree.check_signal(sibling, c), EPERM);
  CHECK_ERROR(tree.check_ptrace(c, 0), EPERM);
  CHECK_ERROR(tree.check_signal(sibling, 0), EPERM);

  CHECK_OK(tree.register_process(1, 0));
  CHECK_OK(tree.register_process(10, a));
  CHECK_OK(tree.register_process(20, b));
  CHECK_OK(tree.register_process(30, c));
  CHECK_OK(tree.register_process(40, sibling));

  const std::vector<ProcessId> expected_root{1, 10, 20, 30, 40};
  const std::vector<ProcessId> expected_a{10, 20, 30};
  const std::vector<ProcessId> expected_b{20, 30};
  const std::vector<ProcessId> expected_c{30};
  const std::vector<ProcessId> expected_sibling{40};
  CHECK(tree.visible_processes(0) == expected_root);
  CHECK(tree.visible_processes(a) == expected_a);
  CHECK(tree.visible_processes(b) == expected_b);
  CHECK(tree.visible_processes(c) == expected_c);
  CHECK(tree.visible_processes(sibling) == expected_sibling);
  CHECK(tree.process_count(a) == 1);

  const auto record_a = tree.prison(a);
  const auto record_b = tree.prison(b);
  CHECK(record_a.has_value() && record_b.has_value());
  if (record_a && record_b) {
    CHECK(prison_check(*record_a, *record_b));
    CHECK(!prison_check(*record_b, *record_a));
  }
  CHECK(prison_check(tree, a, c));
}

void test_pr_path_traversal_interception() {
  JailTree tree;
  const Jid a = create_or_fail(tree, 0, "/jails//escape/./a", 0,
                               kAllAllowBits, 10, 401);
  const Jid b = create_or_fail(tree, a, "/jails/escape/a/b", 0,
                               kAllAllowBits, 10, 402);
  CHECK(a == 401);
  CHECK(b == 402);
  CHECK(tree.prison(a)->pr_path == "/jails/escape/a");

  std::string resolved;
  CHECK_OK(tree.resolve_jail_path(a, "/etc/hosts", resolved));
  CHECK(resolved == "/jails/escape/a/etc/hosts");

  CHECK_OK(tree.resolve_jail_path(a, "sub/./config", resolved));
  CHECK(resolved == "/jails/escape/a/sub/config");

  CHECK_ERROR(tree.resolve_jail_path(a, "../../../../etc/passwd", resolved),
              EPERM);
  CHECK(resolved.empty());
  CHECK_ERROR(tree.resolve_jail_path(a, "/../../etc/passwd", resolved), EPERM);
  CHECK_ERROR(tree.resolve_jail_path(a, "../a2/etc/passwd", resolved), EPERM);
  CHECK_ERROR(tree.resolve_jail_path(b, "../../../../etc", resolved), EPERM);

  CHECK_ERROR(tree.check_cross_jail_path(402, 401, "../../etc"), EPERM);
  CHECK_ERROR(tree.check_cross_jail_path(b, a, "../../etc"), EPERM);
  CHECK_ERROR(tree.check_cross_jail_path(a, b, "../../../../etc"), EPERM);
  CHECK_OK(tree.check_cross_jail_path(a, b, "/etc/hosts"));
}

void test_unified_jail_set_api() {
  JailTree tree;
  JailConfig create_config;
  create_config.pr_path = "/api/jail";
  create_config.pr_securelevel = 1;
  create_config.pr_allow = allow_mask({AllowBit::set_hostname,
                                       AllowBit::mount});
  create_config.children_max = 3;
  CHECK_OK(tree.jail_set(JailSetOperation::create, create_config));
  CHECK(create_config.jid != 0);
  const Jid jid = create_config.jid;
  const auto created = tree.prison(jid);
  CHECK(created.has_value());
  CHECK(created->pr_path == "/api/jail");
  CHECK(created->pr_securelevel == 1);
  CHECK(created->children.max == 3);
  CHECK(created->pr_allow == create_config.pr_allow);

  JailConfig update_level;
  update_level.jid = jid;
  update_level.update_securelevel = true;
  update_level.pr_securelevel = 2;
  CHECK_OK(tree.jail_set(JailSetOperation::update, update_level));
  CHECK(tree.prison(jid)->pr_securelevel == 2);

  JailConfig lower_level;
  lower_level.jid = jid;
  lower_level.update_securelevel = true;
  lower_level.pr_securelevel = 1;
  CHECK_ERROR(tree.jail_set(JailSetOperation::update, lower_level), EPERM);

  JailConfig update_allow;
  update_allow.jid = jid;
  update_allow.update_allow = true;
  update_allow.pr_allow =
      allow_mask({AllowBit::set_hostname});
  CHECK_OK(tree.jail_set(JailSetOperation::update, update_allow));
  CHECK(tree.effective_allow(jid) == update_allow.pr_allow);
  CHECK(!tree.is_allowed(jid, AllowBit::mount));

  JailConfig root_level;
  root_level.jid = 0;
  root_level.update_securelevel = true;
  root_level.pr_securelevel = 1;
  CHECK_OK(tree.jail_set(JailSetOperation::update, root_level));
  CHECK(tree.prison(0)->pr_securelevel == 1);
}

void test_root_minus_one_configuration_and_missing_jail() {
  JailTree tree(JailTreeOptions{.root_securelevel = -1});
  CHECK(tree.prison(0)->pr_securelevel == -1);

  const Jid low = create_or_fail(tree, 0, "/jails/negative-level", -1,
                                 kAllAllowBits, 10);
  CHECK(low >= 0);
  CHECK(tree.effective_securelevel(low) == -1);
  CHECK_OK(tree.check_clear_immutable_flags(low, kSfImmutable, 0));
  CHECK_OK(tree.check_bare_device_write(low));
  CHECK_OK(tree.check_mount(low, AllowBit::mount_devfs));
  CHECK_OK(tree.check_firewall_change(low));

  CHECK_OK(tree.change_securelevel(0, 0, 0));
  CHECK(tree.effective_securelevel(low) == 0);
  CHECK_OK(tree.change_securelevel(low, 0, 0));
  CHECK_ERROR(tree.change_securelevel(low, -1, 0), EPERM);

  CHECK_ERROR(tree.check_clear_immutable_flags(999, kSfImmutable, 0),
              ENOENT);
  CHECK_ERROR(tree.check_bare_device_write(999), ENOENT);
  CHECK_ERROR(tree.check_mount(999), ENOENT);
  CHECK_ERROR(tree.check_unmount(999), ENOENT);
  CHECK_ERROR(tree.check_firewall_change(999), ENOENT);

  JailConfig c_style_config;
  c_style_config.pr_path = "/jails/c-style";
  c_style_config.pr_securelevel = 0;
  c_style_config.pr_allow = 0;
  c_style_config.children_max = 0;
  CHECK(jail_set(tree, JailSetOperation::create, c_style_config) == 0);
  CHECK(c_style_config.jid != 0);
  CHECK(jail_set(tree, JailSetOperation::create, c_style_config) == EEXIST);
}

}  // namespace

int main() {
  test_root_and_path_normalization();
  test_all_declared_allow_bits_are_supported();
  test_ancestor_chain_quota_and_rollback();
  test_destruction_requires_leaf_and_no_processes();
  test_allow_subset_dependency_and_cascade_revoke();
  test_root_revoke_cascades_to_entire_subtree();
  test_securelevel_monotonicity_and_parent_floor();
  test_securelevel_behavior_gates();
  test_capability_gates_are_independent_of_securelevel();
  test_root_securelevel_cascade_gates_descendants();
  test_prison_check_tree_signal_ptrace_and_visibility();
  test_pr_path_traversal_interception();
  test_unified_jail_set_api();
  test_root_minus_one_configuration_and_missing_jail();

  std::cout << "jail_tree tests: " << g_checks << " checks, " << g_failures
            << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
