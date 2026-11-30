#include <algorithm>
#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "mountguard/audit.hpp"
#include "mountguard/mount_tree.hpp"
#include "mountguard/path.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  if (condition) {
    return;
  }
  ++g_failures;
  std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

using mountguard::AuditEngine;
using mountguard::AuditOptions;
using mountguard::MountEntry;
using mountguard::MountOperation;
using mountguard::MountTree;
using mountguard::MountTreeBuildOptions;
using mountguard::NamespaceSpec;
using mountguard::OperationKind;
using mountguard::Propagation;
using mountguard::PropagationReason;
using namespace mountguard::mount_flags;

MountEntry make_entry(std::uint64_t id, std::uint64_t parent,
                      const std::string& path, const std::string& filesystem,
                      std::uint64_t flags = 0, std::uint64_t peer_group = 0,
                      std::uint64_t master_id = 0,
                      const std::string& root = "/") {
  MountEntry entry;
  entry.mount_id = id;
  entry.parent_id = parent;
  entry.peer_group_id = peer_group;
  entry.master_id = master_id;
  entry.mount_point = path;
  entry.root = root;
  entry.flags = flags;
  entry.filesystem = filesystem;
  return entry;
}

bool has_diagnostic(const std::vector<mountguard::Diagnostic>& diagnostics,
                    mountguard::DiagnosticCode code) {
  return std::any_of(
      diagnostics.begin(), diagnostics.end(),
      [code](const mountguard::Diagnostic& diagnostic) {
        return diagnostic.code == code;
      });
}

bool has_finding(const mountguard::AuditReport& report,
                 mountguard::FindingCode code) {
  return std::any_of(
      report.findings.begin(), report.findings.end(),
      [code](const mountguard::Finding& finding) {
        return finding.code == code;
      });
}

bool has_finding(const mountguard::OperationResult& result,
                 mountguard::FindingCode code) {
  return std::any_of(
      result.findings.begin(), result.findings.end(),
      [code](const mountguard::Finding& finding) {
        return finding.code == code;
      });
}

bool has_path(const std::vector<mountguard::MountState>& mounts,
              const std::string& path) {
  return std::any_of(
      mounts.begin(), mounts.end(),
      [&path](const mountguard::MountState& mount) {
        return mount.mount_point == path;
      });
}

bool has_visible_path(const std::vector<mountguard::MountState>& mounts,
                      const std::string& path) {
  return std::any_of(
      mounts.begin(), mounts.end(),
      [&path](const mountguard::MountState& mount) {
        return mount.visible && mount.mount_point == path;
      });
}

AuditOptions focused_options() {
  AuditOptions options;
  options.sensitive_paths = {"/proc/sysrq-trigger", "/sys"};
  options.flag_host_to_tenant_propagation = false;
  return options;
}

void test_path_normalization() {
  mountguard::PathNormalizerOptions options;
  options.cwd = "/work";
  options.symlinks.emplace("/work/link", "../etc");
  options.symlinks.emplace("/etc/alias", "/srv/target");
  options.symlinks.emplace("/loop/a", "/loop/b");
  options.symlinks.emplace("/loop/b", "/loop/a");
  const mountguard::PathNormalizer normalizer(options);

  const mountguard::PathNormalization relative =
      normalizer.normalize("a/./b/../c");
  CHECK(relative.ok);
  CHECK(relative.input_was_relative);
  CHECK(relative.value == "/work/a/c");
  CHECK(relative.changed);

  const mountguard::PathNormalization linked =
      normalizer.normalize("/work/link/conf");
  CHECK(linked.ok);
  CHECK(linked.resolved_symlink);
  CHECK(linked.value == "/etc/conf");

  const mountguard::PathNormalization chained =
      normalizer.normalize("/etc/alias/./child");
  CHECK(chained.ok);
  CHECK(chained.value == "/srv/target/child");

  const mountguard::PathNormalization loop = normalizer.normalize("/loop/a");
  CHECK(!loop.ok);
  CHECK(loop.error.find("limit") != std::string::npos);

  CHECK(mountguard::path_util::is_prefix("/", "/proc/sysrq-trigger"));
  CHECK(mountguard::path_util::is_prefix("/proc", "/proc/sysrq-trigger"));
  CHECK(!mountguard::path_util::is_prefix("/proc", "/process"));
  CHECK(mountguard::path_util::relative_to("/srv", "/srv/a/b") == "/a/b");
  CHECK(mountguard::path_util::relative_to("/", "/srv") == "/srv");
}

void test_mount_tree_validation_and_normalization() {
  MountTreeBuildOptions options;
  options.paths.cwd = "/";
  options.paths.symlinks.emplace("/mnt/link", "/srv/real");

  std::vector<MountEntry> entries{
      make_entry(1, 0, "/", "overlay"),
      make_entry(2, 1, "mnt/link/data", "ext4"),
      make_entry(3, 2, "/srv/real/data/child", "tmpfs"),
  };
  entries[1].root = "data";
  MountTreeBuildOptions relative_options;
  relative_options.paths.symlinks.emplace("/mnt/link", "/srv/real");
  const mountguard::MountTreeBuildResult built =
      MountTree::build(std::move(entries), relative_options);
  CHECK(built.ok());
  CHECK(built.ok() && built.tree->entries()[1].mount_point == "/srv/real/data");
  CHECK(built.ok() && built.tree->entries()[1].root == "/data");
  CHECK(built.tree->entries()[2].mount_point == "/srv/real/data/child");
  CHECK(built.tree->root_id() == 1);
  CHECK(built.tree->is_ancestor(1, 3));
  CHECK(built.tree->topmost_at("/srv/real/data") == 2);

  std::vector<MountEntry> orphan_entries{
      make_entry(1, 0, "/", "overlay"),
      make_entry(2, 99, "/orphan", "tmpfs"),
  };
  const mountguard::MountTreeBuildResult orphan =
      MountTree::build(std::move(orphan_entries), options);
  CHECK(!orphan.ok());
  CHECK(has_diagnostic(orphan.diagnostics,
                       mountguard::DiagnosticCode::kMissingParent));
  CHECK(has_diagnostic(orphan.diagnostics,
                       mountguard::DiagnosticCode::kOrphanMount));

  std::vector<MountEntry> cycle_entries{
      make_entry(1, 2, "/a", "tmpfs"),
      make_entry(2, 1, "/b", "tmpfs"),
  };
  const mountguard::MountTreeBuildResult cycle =
      MountTree::build(std::move(cycle_entries), options);
  CHECK(!cycle.ok());
  CHECK(has_diagnostic(cycle.diagnostics,
                       mountguard::DiagnosticCode::kMountCycle));

  std::vector<MountEntry> outside_entries{
      make_entry(1, 0, "/", "overlay"),
      make_entry(2, 1, "/parent", "tmpfs"),
      make_entry(3, 2, "/elsewhere", "tmpfs"),
  };
  const mountguard::MountTreeBuildResult outside =
      MountTree::build(std::move(outside_entries), options);
  CHECK(!outside.ok());
  CHECK(has_diagnostic(
      outside.diagnostics,
      mountguard::DiagnosticCode::kMountPointOutsideParent));

  std::vector<MountEntry> roots{
      make_entry(1, 0, "/", "overlay"),
      make_entry(2, 0, "/other", "tmpfs"),
  };
  const mountguard::MountTreeBuildResult multiple =
      MountTree::build(std::move(roots), options);
  CHECK(!multiple.ok());
  CHECK(has_diagnostic(multiple.diagnostics,
                       mountguard::DiagnosticCode::kMultipleRoots));
}

NamespaceSpec make_isolated_host() {
  NamespaceSpec host;
  host.id = "host";
  host.is_host = true;
  host.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 1));
  return host;
}

NamespaceSpec make_isolated_tenant() {
  NamespaceSpec tenant;
  tenant.id = "tenant-a";
  tenant.mounts.push_back(make_entry(10, 0, "/", "overlay", 0, 0, 1));
  tenant.mounts.push_back(make_entry(11, 10, "/proc", "proc"));
  tenant.mounts.push_back(
      make_entry(12, 11, "/proc/sysrq-trigger", "devnull", kReadOnly,
                 0, 0, "/dev/null"));
  tenant.mounts.push_back(
      make_entry(13, 10, "/sys", "sysfs", kReadOnly));
  tenant.masked_paths = {"/proc/sysrq-trigger", "/sys"};
  return tenant;
}

void test_valid_isolation_topology() {
  AuditEngine engine({make_isolated_host(), make_isolated_tenant()},
                     focused_options());
  CHECK(engine.valid());
  CHECK(engine.audit().clean());

  MountOperation mount;
  mount.kind = OperationKind::kMount;
  mount.namespace_id = "tenant-a";
  mount.target = "/opt/app";
  mount.filesystem = "tmpfs";
  mount.flags = kReadOnly | kNosuid | kNodev | kNoexec;
  const mountguard::OperationResult result = engine.apply(mount);
  CHECK(result.accepted);
  CHECK(result.propagated.empty());
  CHECK(engine.audit().clean());
  CHECK(engine.mounts("host").size() == 1U);
  CHECK(engine.mounts("tenant-a").size() == 5U);
}

void test_shared_peer_reverse_leak() {
  NamespaceSpec host;
  host.id = "host";
  host.is_host = true;
  host.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 50));

  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 50));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({host, tenant}, options);
  CHECK(engine.valid());

  MountOperation mount;
  mount.kind = OperationKind::kMount;
  mount.namespace_id = "tenant";
  mount.target = "/tenant-data";
  mount.filesystem = "tmpfs";
  const mountguard::OperationResult result = engine.apply(mount);
  CHECK(result.accepted);
  CHECK(has_finding(result, mountguard::FindingCode::kSharedPeerLeak));
  CHECK(result.propagated.size() == 1U);
  CHECK(result.propagated.front().to_namespace_id == "host");
  CHECK(result.propagated.front().from_path == "/tenant-data");
  CHECK(result.propagated.front().to_path == "/tenant-data");
  CHECK(has_path(engine.mounts("host"), "/tenant-data"));

  const mountguard::AuditReport report = engine.audit();
  CHECK(has_finding(
      report,
      mountguard::FindingCode::kSharedPeerGroupAcrossNamespaces));
}

void test_slave_is_one_way_and_host_mount_is_detected() {
  NamespaceSpec host;
  host.id = "host";
  host.is_host = true;
  host.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 70));

  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 0, 70));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({host, tenant}, options);
  CHECK(engine.valid());

  MountOperation host_mount;
  host_mount.kind = OperationKind::kMount;
  host_mount.namespace_id = "host";
  host_mount.target = "/host-update";
  host_mount.filesystem = "tmpfs";
  const mountguard::OperationResult inbound = engine.apply(host_mount);
  CHECK(inbound.accepted);
  CHECK(has_finding(inbound,
                    mountguard::FindingCode::kHostToTenantPropagation));
  CHECK(inbound.propagated.size() == 1U);
  CHECK(inbound.propagated.front().reason == PropagationReason::kSlave);
  CHECK(has_path(engine.mounts("tenant"), "/host-update"));

  MountOperation tenant_mount;
  tenant_mount.kind = OperationKind::kMount;
  tenant_mount.namespace_id = "tenant";
  tenant_mount.target = "/tenant-only";
  tenant_mount.filesystem = "tmpfs";
  const mountguard::OperationResult outbound = engine.apply(tenant_mount);
  CHECK(outbound.accepted);
  CHECK(outbound.propagated.empty());
  CHECK(!has_path(engine.mounts("host"), "/tenant-only"));
  CHECK(!has_finding(outbound, mountguard::FindingCode::kSharedPeerLeak));
}

void test_private_child_unmount_propagates_via_shared_parent() {
  NamespaceSpec host;
  host.id = "host";
  host.is_host = true;
  host.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 80));
  host.mounts.push_back(make_entry(2, 1, "/mask", "tmpfs"));

  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 80));
  tenant.mounts.push_back(make_entry(2, 1, "/mask", "tmpfs"));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({host, tenant}, options);
  CHECK(engine.valid());

  MountOperation unmount;
  unmount.kind = OperationKind::kUnmount;
  unmount.namespace_id = "tenant";
  unmount.target = "/mask";
  const mountguard::OperationResult result = engine.apply(unmount);
  CHECK(result.accepted);
  CHECK(has_finding(result, mountguard::FindingCode::kSharedPeerLeak));
  CHECK(!has_path(engine.mounts("host"), "/mask"));
  CHECK(!has_path(engine.mounts("tenant"), "/mask"));
}

void test_unmount_reveals_sensitive_host_proc() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(make_entry(2, 1, "/proc", "proc"));
  tenant.mounts.push_back(
      make_entry(3, 2, "/proc/sysrq-trigger", "devnull", kReadOnly,
                 0, 0, "/dev/null"));
  tenant.masked_paths = {"/proc/sysrq-trigger"};

  AuditEngine engine({tenant}, focused_options());
  CHECK(engine.valid());
  CHECK(engine.audit().clean());

  MountOperation unmount;
  unmount.kind = OperationKind::kUnmount;
  unmount.namespace_id = "tenant";
  unmount.target = "/proc/sysrq-trigger";
  const mountguard::OperationResult result = engine.apply(unmount);
  CHECK(result.accepted);
  CHECK(has_finding(result,
                    mountguard::FindingCode::kSensitivePathUnmasked));
  CHECK(!has_path(engine.mounts("tenant"), "/proc/sysrq-trigger"));

  const mountguard::AuditReport report = engine.audit();
  CHECK(has_finding(report,
                    mountguard::FindingCode::kSensitivePathExposed));
  CHECK(has_finding(report,
                    mountguard::FindingCode::kMaskNotEffective));
}

void test_read_only_bind_requires_remount() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));

  AuditOptions options;
  options.sensitive_paths.clear();

  AuditEngine vulnerable({tenant}, options);
  CHECK(vulnerable.valid());

  MountOperation bind;
  bind.kind = OperationKind::kBind;
  bind.namespace_id = "tenant";
  bind.source = "/srv/data";
  bind.target = "/data/ro";
  bind.flags = kBind | kReadOnly;
  const mountguard::OperationResult bound = vulnerable.apply(bind);
  CHECK(bound.accepted);
  CHECK(has_finding(
      vulnerable.audit(),
      mountguard::FindingCode::kReadOnlyBindMissingRemount));

  const std::vector<mountguard::MountState> vulnerable_mounts =
      vulnerable.mounts("tenant");
  const auto clone = std::find_if(
      vulnerable_mounts.begin(), vulnerable_mounts.end(),
      [](const mountguard::MountState& mount) {
        return mount.mount_point == "/data/ro";
      });
  CHECK(clone != vulnerable_mounts.end());
  CHECK(clone != vulnerable_mounts.end() &&
        !mountguard::mount_flags::is_read_only(clone->flags));
  CHECK(clone != vulnerable_mounts.end() &&
        clone->pending_read_only_remount);

  AuditEngine hardened({tenant}, options);
  CHECK(hardened.valid());
  CHECK(hardened.apply(bind).accepted);

  MountOperation remount;
  remount.kind = OperationKind::kRemount;
  remount.namespace_id = "tenant";
  remount.target = "/data/ro";
  remount.flags = kRemount | kReadOnly;
  CHECK(hardened.apply(remount).accepted);

  const mountguard::AuditReport hardened_report = hardened.audit();
  CHECK(!has_finding(
      hardened_report,
      mountguard::FindingCode::kReadOnlyBindMissingRemount));
  const std::vector<mountguard::MountState> hardened_mounts =
      hardened.mounts("tenant");
  const auto hardened_clone = std::find_if(
      hardened_mounts.begin(), hardened_mounts.end(),
      [](const mountguard::MountState& mount) {
        return mount.mount_point == "/data/ro";
      });
  CHECK(hardened_clone != hardened_mounts.end() &&
        mountguard::mount_flags::is_read_only(hardened_clone->flags));

  MountOperation broken_remount = remount;
  broken_remount.flags = kReadOnly;
  const mountguard::OperationResult broken = hardened.apply(broken_remount);
  CHECK(!broken.accepted);
  CHECK(has_finding(broken, mountguard::FindingCode::kRemountMissingFlag));
}

void test_pivot_root_old_root_detach() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(make_entry(2, 1, "/newroot", "ext4"));

  AuditOptions options;
  options.sensitive_paths.clear();

  AuditEngine vulnerable({tenant}, options);
  CHECK(vulnerable.valid());
  MountOperation pivot;
  pivot.kind = OperationKind::kPivotRoot;
  pivot.namespace_id = "tenant";
  pivot.target = "/newroot";
  pivot.source = "/";
  pivot.detach = false;
  CHECK(vulnerable.apply(pivot).accepted);
  CHECK(has_finding(
      vulnerable.audit(),
      mountguard::FindingCode::kPivotOldRootNotDetached));

  AuditEngine hardened({tenant}, options);
  CHECK(hardened.valid());
  pivot.detach = true;
  CHECK(hardened.apply(pivot).accepted);
  CHECK(!has_finding(
      hardened.audit(),
      mountguard::FindingCode::kPivotOldRootNotDetached));
  CHECK(has_path(hardened.mounts("tenant"), "/newroot"));
  CHECK(!has_path(hardened.mounts("tenant"), "/"));
}

void test_unbindable_mount_rejects_bind_clone() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(
      make_entry(2, 1, "/immutable", "tmpfs", kUnbindable));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({tenant}, options);
  CHECK(engine.valid());

  MountOperation bind;
  bind.kind = OperationKind::kBind;
  bind.namespace_id = "tenant";
  bind.source = "/immutable";
  bind.target = "/clone";
  const mountguard::OperationResult result = engine.apply(bind);
  CHECK(!result.accepted);
  CHECK(has_finding(result,
                    mountguard::FindingCode::kUnbindableBindDenied));
  CHECK(!has_path(engine.mounts("tenant"), "/clone"));
}

void test_recursive_bind_clones_subtree() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(make_entry(2, 1, "/src", "tmpfs"));
  tenant.mounts.push_back(make_entry(3, 2, "/src/child", "ext4"));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({tenant}, options);
  CHECK(engine.valid());

  MountOperation bind;
  bind.kind = OperationKind::kBind;
  bind.namespace_id = "tenant";
  bind.source = "/src";
  bind.target = "/clone";
  bind.flags = kBind | kRecursive;
  CHECK(engine.apply(bind).accepted);
  CHECK(has_path(engine.mounts("tenant"), "/clone"));
  CHECK(has_path(engine.mounts("tenant"), "/clone/child"));
}

void test_subpath_bypasses_read_only_mask() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(
      make_entry(2, 1, "/sys", "tmpfs", kReadOnly));
  tenant.mounts.push_back(
      make_entry(3, 2, "/sys/kernel", "sysfs"));
  tenant.masked_paths = {"/sys"};

  AuditOptions options;
  options.sensitive_paths = {"/sys"};
  AuditEngine engine({tenant}, options);
  CHECK(engine.valid());
  CHECK(has_finding(
      engine.audit(),
      mountguard::FindingCode::kMaskBypassedBySubpath));

  MountOperation overmount;
  overmount.kind = OperationKind::kMount;
  overmount.namespace_id = "tenant";
  overmount.target = "/sys";
  overmount.filesystem = "sysfs";
  CHECK(engine.apply(overmount).accepted);
  CHECK(has_finding(
      engine.audit(),
      mountguard::FindingCode::kMaskNotEffective));
}

void test_newer_mask_hides_old_submount() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(make_entry(2, 1, "/sys/kernel", "sysfs"));
  tenant.mounts.push_back(
      make_entry(3, 1, "/sys", "tmpfs", kReadOnly));
  tenant.masked_paths = {"/sys"};

  AuditOptions options;
  options.sensitive_paths = {"/sys"};
  AuditEngine engine({tenant}, options);
  CHECK(engine.valid());
  CHECK(engine.audit().clean());
  CHECK(!has_visible_path(engine.mounts("tenant"), "/sys/kernel"));
  CHECK(has_visible_path(engine.mounts("tenant"), "/sys"));
}

void test_newer_ancestor_shadows_declared_mask() {
  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay"));
  tenant.mounts.push_back(
      make_entry(2, 1, "/sys/kernel", "tmpfs", kReadOnly));
  tenant.mounts.push_back(make_entry(3, 1, "/sys", "tmpfs"));
  tenant.masked_paths = {"/sys/kernel"};

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({tenant}, options);
  CHECK(engine.valid());
  CHECK(has_finding(engine.audit(),
                    mountguard::FindingCode::kMaskShadowed));
}

void test_set_propagation_shared_then_private() {
  NamespaceSpec host;
  host.id = "host";
  host.is_host = true;
  host.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 90));

  NamespaceSpec tenant;
  tenant.id = "tenant";
  tenant.mounts.push_back(make_entry(1, 0, "/", "overlay", 0, 0, 90));

  AuditOptions options;
  options.sensitive_paths.clear();
  AuditEngine engine({host, tenant}, options);
  CHECK(engine.valid());

  MountOperation shared;
  shared.kind = OperationKind::kSetPropagation;
  shared.namespace_id = "host";
  shared.target = "/";
  shared.propagation = Propagation::kShared;
  CHECK(engine.apply(shared).accepted);
  CHECK(engine.mounts("host").front().peer_group_id != 0);

  MountOperation make_private;
  make_private.kind = OperationKind::kSetPropagation;
  make_private.namespace_id = "host";
  make_private.target = "/";
  make_private.flags = kPrivate;
  CHECK(engine.apply(make_private).accepted);
  CHECK(engine.mounts("host").front().peer_group_id == 0);
  CHECK(engine.mounts("host").front().master_id == 0);
}

using TestFunction = void (*)();

struct TestCase {
  const char* name;
  TestFunction function;
};

}  // namespace

int main() {
  const std::vector<TestCase> tests{
      {"path normalization", test_path_normalization},
      {"mount tree validation", test_mount_tree_validation_and_normalization},
      {"valid isolation topology", test_valid_isolation_topology},
      {"shared peer reverse leak", test_shared_peer_reverse_leak},
      {"slave one-way propagation", test_slave_is_one_way_and_host_mount_is_detected},
      {"unmount through shared parent",
       test_private_child_unmount_propagates_via_shared_parent},
      {"sensitive unmount exposure", test_unmount_reveals_sensitive_host_proc},
      {"read-only bind remount", test_read_only_bind_requires_remount},
      {"pivot root detach", test_pivot_root_old_root_detach},
      {"unbindable bind rejection", test_unbindable_mount_rejects_bind_clone},
      {"recursive bind", test_recursive_bind_clones_subtree},
      {"masked subpath bypass", test_subpath_bypasses_read_only_mask},
      {"newer mask hides old submount", test_newer_mask_hides_old_submount},
      {"mask shadowed by ancestor", test_newer_ancestor_shadows_declared_mask},
      {"propagation setting", test_set_propagation_shared_then_private},
  };

  for (const TestCase& test : tests) {
    const int failures_before = g_failures;
    test.function();
    if (failures_before == g_failures) {
      std::cout << "PASS " << test.name << '\n';
    } else {
      std::cout << "FAIL " << test.name << '\n';
    }
  }

  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << tests.size() << " tests passed\n";
  return 0;
}
