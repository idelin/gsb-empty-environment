#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "landlock_sim/access.hpp"
#include "landlock_sim/audit.hpp"
#include "landlock_sim/rules.hpp"
#include "landlock_sim/tree.hpp"

namespace {

int failure_count = 0;

#define TEST_CHECK(condition)                                                \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << __func__ << ":" << __LINE__ << ": check failed: "         \
                << #condition << '\n';                                       \
      ++failure_count;                                                       \
      return;                                                                \
    }                                                                        \
  } while (false)

#define TEST_CHECK_ERROR(expression, expected_code)                          \
  do {                                                                       \
    const auto checked_result = (expression);                                \
    if (checked_result ||                                                    \
        checked_result.error().code != (expected_code)) {                    \
      std::cerr << __func__ << ":" << __LINE__                              \
                << ": expected error " << static_cast<int>(expected_code)    \
                << " but got "                                               \
                << (checked_result                                          \
                        ? std::string("success")                            \
                        : std::string("error ") +                           \
                              std::to_string(                               \
                                  static_cast<int>(                          \
                                      checked_result.error().code)));        \
      ++failure_count;                                                       \
      return;                                                                \
    }                                                                        \
  } while (false)

template <typename T>
T require_ok(landlock_sim::Result<T> result, const std::string& what) {
  if (!result) {
    std::cerr << "setup failed for " << what << ": " << result.error().message
              << '\n';
    std::exit(1);
  }
  return std::move(result.value());
}

landlock_sim::NodeId ensure_directory(landlock_sim::FsTree& tree,
                                     const std::string& path) {
  return require_ok(tree.ensure_directory(path), path);
}

landlock_sim::NodeId add_file(landlock_sim::FsTree& tree,
                             const std::string& path) {
  return require_ok(tree.add_regular_file(path), path);
}

landlock_sim::NodeId add_symlink(landlock_sim::FsTree& tree,
                                const std::string& path,
                                const std::string& target) {
  return require_ok(tree.add_symlink(path, target), path);
}

landlock_sim::NodeId add_mount(landlock_sim::FsTree& tree,
                              const std::string& path,
                              const std::string& target) {
  return require_ok(tree.add_mount(path, target), path);
}

landlock_sim::NodeId node_at(const landlock_sim::FsTree& tree,
                            const std::string& path) {
  return require_ok(tree.resolve(path), path).node;
}

landlock_sim::Domain make_domain(const landlock_sim::FsTree& tree,
                                const landlock_sim::LayerSpec& spec) {
  return require_ok(landlock_sim::Domain::create_root(tree, spec),
                    "domain creation");
}

landlock_sim::Domain nest_domain(const landlock_sim::FsTree& tree,
                                const landlock_sim::Domain& parent,
                                const landlock_sim::LayerSpec& spec) {
  return require_ok(parent.nest(tree, spec), "nested domain creation");
}

landlock_sim::Decision check_operation(
    const landlock_sim::FsTree& tree, const landlock_sim::Domain& domain,
    landlock_sim::Operation operation, const std::string& source,
    const std::string& destination = "") {
  landlock_sim::OperationRequest request;
  request.operation = operation;
  request.source = source;
  request.destination = destination;
  return require_ok(domain.check(tree, request), source);
}

landlock_sim::LayerSpec vulnerable_layer_spec() {
  return landlock_sim::LayerSpec{
      landlock_sim::AbiVersion::kV3,
      landlock_sim::access_mask({landlock_sim::FsAccess::kWriteFile,
                                 landlock_sim::FsAccess::kReadFile}),
      {}};
}

bool has_layer_denial(const landlock_sim::Decision& decision,
                      landlock_sim::FsAccess access) {
  for (const auto& layer : decision.layers) {
    if ((layer.denied_access() & landlock_sim::mask_of(access)) != 0u) {
      return true;
    }
  }
  return false;
}

void test_access_rights_and_abi_masks() {
  using namespace landlock_sim;
  TEST_CHECK(mask_of(FsAccess::kExecute) == (1u << 0));
  TEST_CHECK(mask_of(FsAccess::kRefer) == (1u << 13));
  TEST_CHECK(mask_of(FsAccess::kTruncate) == (1u << 14));
  TEST_CHECK(all_fs_access() == ((1u << 15) - 1u));
  TEST_CHECK(file_access_rights() ==
             (mask_of(FsAccess::kExecute) | mask_of(FsAccess::kWriteFile) |
              mask_of(FsAccess::kReadFile) |
              mask_of(FsAccess::kTruncate)));
  TEST_CHECK((directory_only_access() & mask_of(FsAccess::kReadDir)) != 0u);
  TEST_CHECK((directory_only_access() & mask_of(FsAccess::kMakeReg)) != 0u);
  TEST_CHECK((directory_only_access() & mask_of(FsAccess::kRefer)) != 0u);
  TEST_CHECK((directory_only_access() & mask_of(FsAccess::kWriteFile)) == 0u);

  TEST_CHECK((abi_supported_access(AbiVersion::kV1) &
              mask_of(FsAccess::kRefer)) == 0u);
  TEST_CHECK((abi_supported_access(AbiVersion::kV1) &
              mask_of(FsAccess::kTruncate)) == 0u);
  TEST_CHECK((abi_supported_access(AbiVersion::kV2) &
              mask_of(FsAccess::kRefer)) != 0u);
  TEST_CHECK((abi_supported_access(AbiVersion::kV2) &
              mask_of(FsAccess::kTruncate)) == 0u);
  TEST_CHECK(abi_supported_access(AbiVersion::kV3) == all_fs_access());
  TEST_CHECK(abi_supported_access(AbiVersion::kV4) == all_fs_access());
  TEST_CHECK(is_valid_abi(AbiVersion::kV1));
  TEST_CHECK(is_valid_abi(AbiVersion::kV4));
  TEST_CHECK(!is_valid_abi(static_cast<AbiVersion>(0)));
  TEST_CHECK(!is_valid_abi(static_cast<AbiVersion>(5)));

  TEST_CHECK(to_string(access_mask({FsAccess::kWriteFile,
                                    FsAccess::kTruncate})) ==
             "WRITE_FILE|TRUNCATE");
}

void test_rule_validation() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/etc");
  const NodeId directory = node_at(tree, "/etc");
  const NodeId file = add_file(tree, "/etc/shadow");

  const LayerSpec unsupported_v1{
      AbiVersion::kV1, mask_of(FsAccess::kRefer), {}};
  TEST_CHECK_ERROR(Domain::create_root(tree, unsupported_v1),
                   ErrorCode::kUnsupportedAccess);

  const LayerSpec unsupported_v2{
      AbiVersion::kV2, mask_of(FsAccess::kTruncate), {}};
  TEST_CHECK_ERROR(Domain::create_root(tree, unsupported_v2),
                   ErrorCode::kUnsupportedAccess);

  const LayerSpec unknown_bit{AbiVersion::kV4, 1u << 15, {}};
  TEST_CHECK_ERROR(Domain::create_root(tree, unknown_bit),
                   ErrorCode::kUnsupportedAccess);

  const LayerSpec invalid_abi{static_cast<AbiVersion>(9), 0u, {}};
  TEST_CHECK_ERROR(Domain::create_root(tree, invalid_abi),
                   ErrorCode::kInvalidAbi);

  const LayerSpec not_handled{
      AbiVersion::kV4,
      mask_of(FsAccess::kWriteFile),
      {PathRule{directory, mask_of(FsAccess::kReadFile)}}};
  TEST_CHECK_ERROR(Domain::create_root(tree, not_handled),
                   ErrorCode::kAccessNotHandled);

  const LayerSpec directory_right_on_file{
      AbiVersion::kV4,
      access_mask({FsAccess::kReadDir, FsAccess::kMakeReg,
                   FsAccess::kRefer}),
      {PathRule{file, access_mask({FsAccess::kReadDir, FsAccess::kMakeReg,
                                   FsAccess::kRefer})}}};
  TEST_CHECK_ERROR(Domain::create_root(tree, directory_right_on_file),
                   ErrorCode::kDirectoryOnlyAccessOnFile);

  const LayerSpec file_rights_are_valid{
      AbiVersion::kV4,
      access_mask({FsAccess::kExecute, FsAccess::kWriteFile,
                   FsAccess::kReadFile, FsAccess::kTruncate}),
      {PathRule{file, access_mask({FsAccess::kReadFile,
                                   FsAccess::kTruncate})}}};
  const Result<Domain> valid = Domain::create_root(tree, file_rights_are_valid);
  TEST_CHECK(valid.ok());
}

void test_same_layer_rule_union_and_backtracking() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp");
  ensure_directory(tree, "/tmp/sub");
  add_file(tree, "/tmp/sub/file");

  const LayerSpec spec{
      AbiVersion::kV4,
      access_mask({FsAccess::kReadFile, FsAccess::kWriteFile}),
      {PathRule{node_at(tree, "/tmp"), mask_of(FsAccess::kReadFile)},
       PathRule{node_at(tree, "/tmp/sub"), mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = make_domain(tree, spec);

  const Decision write_decision = check_operation(
      tree, domain, Operation::kWriteFile, "/tmp/sub/file");
  TEST_CHECK(write_decision.allowed);
  TEST_CHECK(check_operation(tree, domain, Operation::kReadFile,
                             "/tmp/sub/file")
                 .allowed);
}

void test_multilayer_intersection_and_default_allow() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp/work");
  add_file(tree, "/tmp/work/file");
  ensure_directory(tree, "/secret");
  add_file(tree, "/secret/file");

  const NodeId work = node_at(tree, "/tmp/work");
  const LayerSpec first{
      AbiVersion::kV4,
      access_mask({FsAccess::kWriteFile, FsAccess::kReadFile}),
      {PathRule{work, mask_of(FsAccess::kWriteFile)}}};
  const LayerSpec second{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{work, mask_of(FsAccess::kWriteFile)}}};

  const Domain domain =
      nest_domain(tree, make_domain(tree, first), second);
  TEST_CHECK(check_operation(tree, domain, Operation::kWriteFile,
                             "/tmp/work/file")
                 .allowed);
  const Decision read_decision = check_operation(
      tree, domain, Operation::kReadFile, "/tmp/work/file");
  TEST_CHECK(!read_decision.allowed);
  TEST_CHECK(has_layer_denial(read_decision, FsAccess::kReadFile));
  TEST_CHECK(!has_layer_denial(read_decision, FsAccess::kWriteFile));

  const LayerSpec read_unhandled{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{node_at(tree, "/tmp/work"), mask_of(FsAccess::kWriteFile)}}};
  const Domain read_unhandled_domain = make_domain(tree, read_unhandled);
  TEST_CHECK(check_operation(tree, read_unhandled_domain, Operation::kReadFile,
                             "/secret/file")
                 .allowed);
  TEST_CHECK(!check_operation(tree, read_unhandled_domain,
                              Operation::kWriteFile, "/secret/file")
                  .allowed);
}

void test_child_cannot_amplify_parent() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/secret");
  add_file(tree, "/secret/file");

  const NodeId secret = node_at(tree, "/secret");
  const LayerSpec parent{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile), {}};
  const LayerSpec child{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{secret, mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = nest_domain(tree, make_domain(tree, parent), child);
  const Decision decision = check_operation(
      tree, domain, Operation::kWriteFile, "/secret/file");
  TEST_CHECK(!decision.allowed);
  TEST_CHECK(decision.first_failed_layer().has_value());
  TEST_CHECK(decision.first_failed_layer().value() == 0u);
}

void test_truncate_is_independent_from_read_only() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/etc");
  add_file(tree, "/etc/shadow");

  const LayerSpec no_truncate_handle{
      AbiVersion::kV3,
      access_mask({FsAccess::kWriteFile, FsAccess::kReadFile}),
      {PathRule{node_at(tree, "/etc"), mask_of(FsAccess::kReadFile)}}};
  const Domain vulnerable = make_domain(tree, no_truncate_handle);
  TEST_CHECK(!check_operation(tree, vulnerable, Operation::kWriteFile,
                              "/etc/shadow")
                  .allowed);
  TEST_CHECK(check_operation(tree, vulnerable, Operation::kTruncate,
                             "/etc/shadow")
                 .allowed);

  const LayerSpec truncate_handled{
      AbiVersion::kV3, mask_of(FsAccess::kTruncate), {}};
  const Domain protected_domain =
      nest_domain(tree, make_domain(tree, vulnerable_layer_spec()),
                  truncate_handled);
  TEST_CHECK(!check_operation(tree, protected_domain, Operation::kTruncate,
                              "/etc/shadow")
                  .allowed);
}

void test_refer_is_default_denied_when_any_fs_is_handled() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/source");
  ensure_directory(tree, "/destination");
  add_file(tree, "/source/file");

  const LayerSpec no_refer_handle{
      AbiVersion::kV2, mask_of(FsAccess::kReadFile), {}};
  const Domain domain = make_domain(tree, no_refer_handle);
  const Decision rename_decision =
      check_operation(tree, domain, Operation::kRename, "/source/file",
                      "/destination/file");
  TEST_CHECK(!rename_decision.allowed);
  TEST_CHECK(has_layer_denial(rename_decision, FsAccess::kRefer));

  const LayerSpec v1_any_fs{AbiVersion::kV1,
                            mask_of(FsAccess::kReadFile), {}};
  const Domain v1_domain = make_domain(tree, v1_any_fs);
  const Decision v1_rename =
      check_operation(tree, v1_domain, Operation::kRename, "/source/file",
                      "/destination/file");
  TEST_CHECK(!v1_rename.allowed);
  TEST_CHECK(has_layer_denial(v1_rename, FsAccess::kRefer));

  const LayerSpec no_fs_handled{AbiVersion::kV2, 0u, {}};
  const Domain unconfined = make_domain(tree, no_fs_handled);
  TEST_CHECK(check_operation(tree, unconfined, Operation::kRename,
                             "/source/file", "/destination/file")
                 .allowed);
}

void test_reparenting_privilege_escalation_is_blocked() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/ro");
  ensure_directory(tree, "/ro/config");
  add_file(tree, "/ro/config/settings");
  ensure_directory(tree, "/rw");

  const AccessMask handled = access_mask(
      {FsAccess::kExecute, FsAccess::kWriteFile, FsAccess::kReadFile,
       FsAccess::kReadDir, FsAccess::kRemoveDir, FsAccess::kRemoveFile,
       FsAccess::kMakeDir, FsAccess::kMakeReg, FsAccess::kMakeSym,
       FsAccess::kRefer});
  const LayerSpec restrictive{
      AbiVersion::kV4, handled,
      {PathRule{node_at(tree, "/ro"),
                access_mask({FsAccess::kReadDir, FsAccess::kExecute,
                             FsAccess::kRemoveDir, FsAccess::kRefer})},
       PathRule{node_at(tree, "/ro/config"),
                access_mask({FsAccess::kReadDir, FsAccess::kReadFile,
                             FsAccess::kExecute})},
       PathRule{node_at(tree, "/rw"),
                access_mask({FsAccess::kWriteFile, FsAccess::kReadDir,
                             FsAccess::kMakeDir, FsAccess::kMakeReg,
                             FsAccess::kMakeSym, FsAccess::kRefer})}}};
  const Domain domain = make_domain(tree, restrictive);
  const Decision decision =
      check_operation(tree, domain, Operation::kRename, "/ro/config",
                      "/rw/config");
  TEST_CHECK(!decision.allowed);
  TEST_CHECK(decision.layers.size() == 1u);
  TEST_CHECK(decision.layers[0].escalation_gain != 0u);
  TEST_CHECK((decision.layers[0].escalation_gain &
              mask_of(FsAccess::kWriteFile)) != 0u);
  TEST_CHECK(decision.layers[0].sites[0].passed());
  TEST_CHECK(decision.layers[0].sites[1].passed());

  const LayerSpec equal_permissions{
      AbiVersion::kV4, all_fs_access(),
      {PathRule{node_at(tree, "/ro"), all_fs_access()},
       PathRule{node_at(tree, "/rw"), all_fs_access()}}};
  const Domain safe_domain = make_domain(tree, equal_permissions);
  TEST_CHECK(check_operation(tree, safe_domain, Operation::kRename,
                             "/ro/config", "/rw/config")
                 .allowed);
}

void test_hard_link_no_gain_invariant() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tools");
  add_file(tree, "/tools/program");
  ensure_directory(tree, "/work");

  const LayerSpec restrictive{
      AbiVersion::kV4,
      access_mask({FsAccess::kReadFile, FsAccess::kExecute,
                   FsAccess::kWriteFile, FsAccess::kMakeReg,
                   FsAccess::kRefer}),
      {PathRule{node_at(tree, "/tools"),
                access_mask({FsAccess::kReadFile, FsAccess::kExecute,
                             FsAccess::kRefer})},
       PathRule{node_at(tree, "/work"),
                access_mask({FsAccess::kWriteFile, FsAccess::kMakeReg,
                             FsAccess::kRefer})}}};
  const Domain domain = make_domain(tree, restrictive);
  const Decision decision =
      check_operation(tree, domain, Operation::kLink, "/tools/program",
                      "/work/program");
  TEST_CHECK(!decision.allowed);
  TEST_CHECK((decision.layers[0].escalation_gain &
              mask_of(FsAccess::kWriteFile)) != 0u);

  const LayerSpec equal{
      AbiVersion::kV4,
      access_mask({FsAccess::kReadFile, FsAccess::kExecute,
                   FsAccess::kMakeReg, FsAccess::kRefer}),
      {PathRule{node_at(tree, "/tools"),
                access_mask({FsAccess::kReadFile, FsAccess::kExecute,
                             FsAccess::kMakeReg, FsAccess::kRefer})},
       PathRule{node_at(tree, "/work"),
                access_mask({FsAccess::kReadFile, FsAccess::kExecute,
                             FsAccess::kMakeReg, FsAccess::kRefer})}}};
  const Domain safe_domain = make_domain(tree, equal);
  TEST_CHECK(check_operation(tree, safe_domain, Operation::kLink,
                             "/tools/program", "/work/program")
                 .allowed);
}

void test_symlink_and_mount_do_not_bypass_rules() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp/work");
  ensure_directory(tree, "/var/lib/app");
  add_file(tree, "/var/lib/app/secret");
  add_symlink(tree, "/tmp/work/escape", "/var/lib/app");
  add_mount(tree, "/tmp/work/mnt", "/var/lib/app");

  const LayerSpec work_only{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{node_at(tree, "/tmp/work"), mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = make_domain(tree, work_only);
  TEST_CHECK(!check_operation(tree, domain, Operation::kWriteFile,
                              "/tmp/work/escape/secret")
                  .allowed);
  TEST_CHECK(!check_operation(tree, domain, Operation::kWriteFile,
                              "/tmp/work/mnt/secret")
                  .allowed);

  const Result<ResolvedPath> mounted =
      tree.resolve("/tmp/work/mnt/secret");
  TEST_CHECK(mounted.ok());
  TEST_CHECK(mounted.value().crossed_mount);
  TEST_CHECK(mounted.value().canonical_path == "/var/lib/app/secret");
}

void test_all_make_operations_and_special_rights() {
  using namespace landlock_sim;
  FsTree tree;
  const NodeId sandbox = ensure_directory(tree, "/sandbox");

  const AccessMask make_rights =
      access_mask({FsAccess::kMakeChar, FsAccess::kMakeDir,
                   FsAccess::kMakeReg, FsAccess::kMakeSock,
                   FsAccess::kMakeFifo, FsAccess::kMakeBlock,
                   FsAccess::kMakeSym});
  const LayerSpec all_make{
      AbiVersion::kV4, make_rights, {PathRule{sandbox, make_rights}}};
  const Domain domain = make_domain(tree, all_make);

  const std::vector<Operation> operations{
      Operation::kMakeChar, Operation::kMakeDir,  Operation::kMakeReg,
      Operation::kMakeSock, Operation::kMakeFifo, Operation::kMakeBlock,
      Operation::kMakeSym};
  for (const Operation operation : operations) {
    TEST_CHECK(check_operation(tree, domain, operation, "/sandbox/new-node")
                   .allowed);
  }

  const LayerSpec regular_only{
      AbiVersion::kV4, make_rights,
      {PathRule{sandbox, mask_of(FsAccess::kMakeReg)}}};
  const Domain regular_domain = make_domain(tree, regular_only);
  TEST_CHECK(check_operation(tree, regular_domain, Operation::kMakeReg,
                             "/sandbox/file")
                 .allowed);
  TEST_CHECK(!check_operation(tree, regular_domain, Operation::kMakeDir,
                              "/sandbox/directory")
                  .allowed);
  TEST_CHECK(!check_operation(tree, regular_domain, Operation::kMakeSym,
                              "/sandbox/link")
                  .allowed);
}

void test_nested_symlink_alias_enumeration_and_audit() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp/work");
  ensure_directory(tree, "/var/lib/app");
  ensure_directory(tree, "/etc");
  add_file(tree, "/etc/shadow");
  add_symlink(tree, "/var/lib/app/outside", "/etc");
  add_symlink(tree, "/tmp/work/escape", "/var/lib/app");
  ensure_directory(tree, "/var/lib/other");

  const std::vector<std::string> paths = tree.enumerate_paths();
  TEST_CHECK(std::find(paths.begin(), paths.end(),
                       "/tmp/work/escape/outside/shadow") != paths.end());

  const LayerSpec permissive{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{tree.root_id(), mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = make_domain(tree, permissive);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "nested-work-escape", IsolationKind::kDenyEscape, "/tmp/work", "",
      mask_of(FsAccess::kWriteFile)});
  const AuditReport report = audit(tree, domain, assertions);
  bool found_nested = false;
  for (const AuditViolation& violation : report.violations) {
    if (violation.requested_path == "/tmp/work/escape/outside/shadow") {
      found_nested = true;
      TEST_CHECK(violation.resolved_path == "/etc/shadow");
    }
  }
  TEST_CHECK(found_nested);
}

void test_audit_path_access_and_layer_reporting() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/etc");
  add_file(tree, "/etc/shadow");

  const LayerSpec omission{
      AbiVersion::kV3, mask_of(FsAccess::kReadFile), {}};
  const Domain vulnerable = make_domain(tree, omission);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "shadow-readonly", IsolationKind::kDenyPathAccess, "/etc/shadow", "",
      access_mask({FsAccess::kWriteFile, FsAccess::kTruncate})});
  const AuditReport report = audit(tree, vulnerable, assertions);
  TEST_CHECK(!report.clean());
  TEST_CHECK(report.violations.size() == 2u);
  for (const AuditViolation& violation : report.violations) {
    TEST_CHECK(!violation.weak_layers.empty());
    TEST_CHECK(violation.weak_layers[0] == 0u);
    TEST_CHECK(violation.detail.find("does not handle") != std::string::npos);
  }

  const LayerSpec protected_spec{
      AbiVersion::kV3,
      access_mask({FsAccess::kWriteFile, FsAccess::kTruncate}),
      {}};
  const Domain protected_domain = make_domain(tree, protected_spec);
  TEST_CHECK(audit(tree, protected_domain, assertions).clean());

  const LayerSpec explicitly_grants{
      AbiVersion::kV3,
      access_mask({FsAccess::kWriteFile, FsAccess::kTruncate}),
      {PathRule{node_at(tree, "/etc"),
                access_mask({FsAccess::kWriteFile, FsAccess::kTruncate})}}};
  const Domain permissive = make_domain(tree, explicitly_grants);
  const AuditReport grant_report = audit(tree, permissive, assertions);
  TEST_CHECK(!grant_report.clean());
  TEST_CHECK(grant_report.violations[0].weak_layers[0] == 0u);
  TEST_CHECK(grant_report.violations[0].detail.find("explicitly grants") !=
             std::string::npos);
}

void test_audit_reports_multiple_weak_layers() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/etc");
  add_file(tree, "/etc/shadow");

  const LayerSpec grant{
      AbiVersion::kV3, mask_of(FsAccess::kWriteFile),
      {PathRule{node_at(tree, "/etc"), mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = nest_domain(tree, make_domain(tree, grant), grant);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "shadow-write", IsolationKind::kDenyPathAccess, "/etc/shadow", "",
      mask_of(FsAccess::kWriteFile)});
  const AuditReport report = audit(tree, domain, assertions);
  TEST_CHECK(!report.clean());
  TEST_CHECK(report.violations.size() == 1u);
  TEST_CHECK(report.violations[0].weak_layers.size() == 2u);
  TEST_CHECK(report.violations[0].weak_layers[0] == 0u);
  TEST_CHECK(report.violations[0].weak_layers[1] == 1u);
}

void test_audit_escape_via_symlink_and_mount() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp/work");
  ensure_directory(tree, "/var/lib/app");
  add_file(tree, "/var/lib/app/secret");
  add_symlink(tree, "/tmp/work/escape", "/var/lib/app");
  add_mount(tree, "/tmp/work/mnt", "/var/lib/app");

  const LayerSpec permissive{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{tree.root_id(), mask_of(FsAccess::kWriteFile)}}};
  const Domain domain = make_domain(tree, permissive);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "work-escape", IsolationKind::kDenyEscape, "/tmp/work", "",
      mask_of(FsAccess::kWriteFile)});
  const AuditReport report = audit(tree, domain, assertions);
  TEST_CHECK(!report.clean());
  bool found_symlink_escape = false;
  bool found_mount_escape = false;
  for (const AuditViolation& violation : report.violations) {
    TEST_CHECK(violation.weak_layers[0] == 0u);
    if (violation.requested_path == "/tmp/work/escape/secret") {
      found_symlink_escape = true;
      TEST_CHECK(violation.resolved_path == "/var/lib/app/secret");
    }
    if (violation.requested_path == "/tmp/work/mnt/secret") {
      found_mount_escape = true;
      TEST_CHECK(violation.resolved_path == "/var/lib/app/secret");
    }
  }
  TEST_CHECK(found_symlink_escape);
  TEST_CHECK(found_mount_escape);

  const LayerSpec safe_spec{
      AbiVersion::kV4, mask_of(FsAccess::kWriteFile),
      {PathRule{node_at(tree, "/tmp/work"), mask_of(FsAccess::kWriteFile)}}};
  const Domain safe_domain = make_domain(tree, safe_spec);
  TEST_CHECK(audit(tree, safe_domain, assertions).clean());
}

void test_audit_rename_gain() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/ro");
  ensure_directory(tree, "/ro/config");
  add_file(tree, "/ro/config/settings");
  ensure_directory(tree, "/rw");

  const AccessMask handled = access_mask(
      {FsAccess::kExecute, FsAccess::kWriteFile, FsAccess::kReadFile,
       FsAccess::kReadDir, FsAccess::kRemoveDir, FsAccess::kRemoveFile,
       FsAccess::kMakeDir, FsAccess::kMakeReg, FsAccess::kMakeSym,
       FsAccess::kRefer});
  const LayerSpec restrictive{
      AbiVersion::kV4, handled,
      {PathRule{node_at(tree, "/ro"),
                access_mask({FsAccess::kReadDir, FsAccess::kExecute,
                             FsAccess::kRemoveDir, FsAccess::kRefer})},
       PathRule{node_at(tree, "/ro/config"),
                access_mask({FsAccess::kReadDir, FsAccess::kReadFile,
                             FsAccess::kExecute})},
       PathRule{node_at(tree, "/rw"),
                access_mask({FsAccess::kWriteFile, FsAccess::kReadDir,
                             FsAccess::kMakeDir, FsAccess::kMakeReg,
                             FsAccess::kMakeSym, FsAccess::kRefer})}}};
  const Domain safe_domain = make_domain(tree, restrictive);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "no-config-reparent", IsolationKind::kDenyRenameGain, "/ro/config",
      "/rw", all_fs_access()});
  TEST_CHECK(audit(tree, safe_domain, assertions).clean());

  const LayerSpec permissive{
      AbiVersion::kV4, all_fs_access(),
      {PathRule{tree.root_id(), all_fs_access()}}};
  const Domain unsafe_domain = make_domain(tree, permissive);
  const AuditReport report = audit(tree, unsafe_domain, assertions);
  TEST_CHECK(!report.clean());
  TEST_CHECK(!report.violations.empty());
  TEST_CHECK(!report.violations[0].weak_layers.empty());
  TEST_CHECK(report.violations[0].detail.find("REFER") != std::string::npos);
}

void test_audit_link_gain() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tools");
  add_file(tree, "/tools/program");
  ensure_directory(tree, "/work");

  const LayerSpec permissive{
      AbiVersion::kV4, all_fs_access(),
      {PathRule{tree.root_id(), all_fs_access()}}};
  const Domain domain = make_domain(tree, permissive);
  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "no-tool-link", IsolationKind::kDenyLinkGain, "/tools", "/work",
      all_fs_access()});
  const AuditReport report = audit(tree, domain, assertions);
  TEST_CHECK(!report.clean());
  TEST_CHECK(!report.violations.empty());
  TEST_CHECK(report.violations[0].kind == IsolationKind::kDenyLinkGain);
}

void test_symlink_loop_and_topology_errors() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp");
  add_symlink(tree, "/tmp/loop-a", "/tmp/loop-b");
  add_symlink(tree, "/tmp/loop-b", "/tmp/loop-a");
  TEST_CHECK_ERROR(tree.resolve("/tmp/loop-a"), ErrorCode::kSymlinkLoop);

  ensure_directory(tree, "/mnt");
  ensure_directory(tree, "/mnt/sub");
  TEST_CHECK_ERROR(tree.add_mount("/mnt/sub", "/mnt"),
                   ErrorCode::kInvalidMount);
  add_file(tree, "/tmp/plain");
  TEST_CHECK_ERROR(tree.add_mount("/mnt/file-mount", "/tmp/plain"),
                   ErrorCode::kInvalidMount);
}

void test_domain_without_layers_is_permissive() {
  using namespace landlock_sim;
  FsTree tree;
  ensure_directory(tree, "/tmp");
  add_file(tree, "/tmp/file");
  const Domain domain;
  TEST_CHECK(check_operation(tree, domain, Operation::kWriteFile,
                             "/tmp/file")
                 .allowed);

  std::vector<IsolationAssertion> assertions;
  assertions.push_back(IsolationAssertion{
      "any-write", IsolationKind::kDenyPathAccess, "/tmp/file", "",
      mask_of(FsAccess::kWriteFile)});
  const AuditReport report = audit(tree, domain, assertions);
  TEST_CHECK(!report.clean());
  TEST_CHECK(report.violations[0].weak_layers.empty());
}

void test_layer_stack_limit() {
  using namespace landlock_sim;
  FsTree tree;
  const LayerSpec empty{AbiVersion::kV4, 0u, {}};
  Domain domain = make_domain(tree, empty);
  for (std::size_t index = 1u; index < 16u; ++index) {
    domain = nest_domain(tree, domain, empty);
  }
  TEST_CHECK(domain.layers().size() == 16u);
  TEST_CHECK_ERROR(domain.nest(tree, empty), ErrorCode::kTooManyLayers);
}

struct TestCase {
  const char* name;
  void (*function)();
};

}  // namespace

int main() {
  const std::vector<TestCase> tests{
      {"access_rights_and_abi_masks", test_access_rights_and_abi_masks},
      {"rule_validation", test_rule_validation},
      {"same_layer_rule_union_and_backtracking",
       test_same_layer_rule_union_and_backtracking},
      {"multilayer_intersection_and_default_allow",
       test_multilayer_intersection_and_default_allow},
      {"child_cannot_amplify_parent", test_child_cannot_amplify_parent},
      {"truncate_is_independent_from_read_only",
       test_truncate_is_independent_from_read_only},
      {"refer_is_default_denied_when_any_fs_is_handled",
       test_refer_is_default_denied_when_any_fs_is_handled},
      {"reparenting_privilege_escalation_is_blocked",
       test_reparenting_privilege_escalation_is_blocked},
      {"hard_link_no_gain_invariant", test_hard_link_no_gain_invariant},
      {"symlink_and_mount_do_not_bypass_rules",
       test_symlink_and_mount_do_not_bypass_rules},
      {"all_make_operations_and_special_rights",
       test_all_make_operations_and_special_rights},
      {"nested_symlink_alias_enumeration_and_audit",
       test_nested_symlink_alias_enumeration_and_audit},
      {"audit_path_access_and_layer_reporting",
       test_audit_path_access_and_layer_reporting},
      {"audit_reports_multiple_weak_layers",
       test_audit_reports_multiple_weak_layers},
      {"audit_escape_via_symlink_and_mount",
       test_audit_escape_via_symlink_and_mount},
      {"audit_rename_gain", test_audit_rename_gain},
      {"audit_link_gain", test_audit_link_gain},
      {"symlink_loop_and_topology_errors",
       test_symlink_loop_and_topology_errors},
      {"domain_without_layers_is_permissive",
       test_domain_without_layers_is_permissive},
      {"layer_stack_limit", test_layer_stack_limit},
  };

  for (const TestCase& test : tests) {
    const int before = failure_count;
    test.function();
    std::cout << (failure_count == before ? "[ PASS ] " : "[ FAIL ] ")
              << test.name << '\n';
  }
  std::cout << failure_count << " failed check(s)\n";
  return failure_count == 0 ? 0 : 1;
}
