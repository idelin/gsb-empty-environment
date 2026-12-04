#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/path_guard.hpp"
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/sim_vfs.hpp"

#include <filesystem>
#include <string>

using namespace ss;
using namespace ss_test;

namespace {

DirHandle openSimRoot(SimVfs& vfs) {
    DirHandle root = DirHandle::invalid();
    FileStat stat;
    int err = 0;
    SS_CHECK_EQ(vfs.openRoot("", root, stat, err), ScanStatus::Ok);
    return root;
}

bool hasEventCode(const ResolveOutcome& outcome, AuditCode code) {
    for (const AuditEvent& event : outcome.trace.events) {
        if (event.code == code) {
            return true;
        }
    }
    return false;
}

} // namespace

SS_TEST(resolver_resolves_plain_directory_and_file) {
    SimVfs vfs;
    vfs.addDirectory("d/sub").addFile("d/sub/file.txt", "hello");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard root_guard(vfs, root);

    ResolveOutcome dir_outcome = resolveJailed(vfs, root, "d/sub");
    SS_CHECK_EQ(dir_outcome.status, ScanStatus::Ok);
    SS_CHECK_TRUE(dir_outcome.final_is_directory);
    SS_CHECK_EQ(dir_outcome.normalized_path, std::string("d/sub"));
    SS_CHECK_TRUE(dir_outcome.final_directory.valid());
    DirHandleGuard final_guard(vfs, dir_outcome.final_directory);

    ResolveOutcome file_outcome = resolveJailed(vfs, root, "d/sub/file.txt");
    SS_CHECK_EQ(file_outcome.status, ScanStatus::Ok);
    SS_CHECK_FALSE(file_outcome.final_is_directory);
    SS_CHECK_EQ(file_outcome.normalized_path, std::string("d/sub/file.txt"));
    SS_CHECK_EQ(file_outcome.final_stat.size, 5U);
}

SS_TEST(resolver_detects_symlink_cycle) {
    SimVfs vfs;
    vfs.addSymlink("loop_a", "loop_b");
    vfs.addSymlink("loop_b", "loop_a");
    vfs.addSymlink("self_loop", "self_loop");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);

    ResolveOutcome cycle = resolveJailed(vfs, root, "loop_a");
    SS_CHECK_EQ(cycle.status, ScanStatus::SymlinkLoop);
    SS_CHECK_TRUE(hasEventCode(cycle, AuditCode::SymlinkLoopDetected));
    SS_CHECK_TRUE(cycle.trace.symlink_hops >= 2U);

    ResolveOutcome self = resolveJailed(vfs, root, "self_loop");
    SS_CHECK_EQ(self.status, ScanStatus::SymlinkLoop);
    SS_CHECK_TRUE(hasEventCode(self, AuditCode::SymlinkLoopDetected));
}

SS_TEST(resolver_enforces_hop_budget) {
    SimVfs vfs;
    const int chain_length = 12;
    for (int i = 0; i < chain_length; ++i) {
        const std::string name = "link" + std::to_string(i);
        const std::string target = "link" + std::to_string(i + 1);
        vfs.addSymlink(name, target);
    }
    vfs.addFile("link12", "target-file");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);

    ResolveOptions options;
    options.max_symlink_hops = 4;
    ResolveOutcome outcome = resolveJailed(vfs, root, "link0", options);
    SS_CHECK_EQ(outcome.status, ScanStatus::SymlinkLoop);
    SS_CHECK_TRUE(hasEventCode(outcome, AuditCode::ResolverHopLimit));
}

SS_TEST(resolver_rejects_parent_escape) {
    SimVfs vfs;
    vfs.addDirectory("links");
    vfs.addSymlink("links/evil", "../../../etc/passwd");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);

    ResolveOutcome outcome = resolveJailed(vfs, root, "links/evil");
    SS_CHECK_EQ(outcome.status, ScanStatus::SymlinkEscape);
    SS_CHECK_TRUE(hasEventCode(outcome, AuditCode::SymlinkEscapeRejected));
    SS_CHECK_FALSE(isPathContained("a/../../b"));
    SS_CHECK_TRUE(isPathContained("a/b/c"));
}

SS_TEST(resolver_jails_absolute_target_to_root) {
    SimVfs vfs;
    vfs.addFile("etc/passwd", "root:x:0:0");
    vfs.addSymlink("abs_link", "/etc/passwd");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);

    ResolveOutcome outcome = resolveJailed(vfs, root, "abs_link");
    SS_CHECK_EQ(outcome.status, ScanStatus::Ok);
    SS_CHECK_EQ(outcome.normalized_path, std::string("etc/passwd"));

    SimVfs other;
    other.addSymlink("abs_missing", "/nonexistent/thing");
    DirHandle other_root = openSimRoot(other);
    DirHandleGuard other_guard(other, other_root);
    ResolveOutcome missing = resolveJailed(other, other_root, "abs_missing");
    SS_CHECK_EQ(missing.status, ScanStatus::NotFound);
}

SS_TEST(resolver_rejects_overlong_component_and_path) {
    SimVfs vfs;
    const std::string long_name(300, 'n');
    vfs.addFile(long_name, "x");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);

    ResolveOutcome name_outcome = resolveJailed(vfs, root, long_name);
    SS_CHECK_EQ(name_outcome.status, ScanStatus::NameTooLong);
    SS_CHECK_TRUE(hasEventCode(name_outcome, AuditCode::NameTooLong));

    SimVfs deep;
    std::string deep_path;
    for (int i = 0; i < 24; ++i) {
        const std::string component(200, static_cast<char>('a' + (i % 26)));
        deep_path = deep_path.empty() ? component : deep_path + "/" + component;
    }
    deep.addDirectory(deep_path);
    DirHandle deep_root = openSimRoot(deep);
    DirHandleGuard deep_guard(deep, deep_root);
    ResolveOutcome path_outcome = resolveJailed(deep, deep_root, deep_path);
    SS_CHECK_EQ(path_outcome.status, ScanStatus::PathTooLong);
    SS_CHECK_TRUE(hasEventCode(path_outcome, AuditCode::PathTooLong));
}

SS_TEST(resolver_reports_not_directory) {
    SimVfs vfs;
    vfs.addFile("a_file", "data");
    DirHandle root = openSimRoot(vfs);
    DirHandleGuard guard(vfs, root);
    ResolveOutcome outcome = resolveJailed(vfs, root, "a_file/child");
    SS_CHECK_EQ(outcome.status, ScanStatus::NotDirectory);
    SS_CHECK_TRUE(hasEventCode(outcome, AuditCode::ComponentNotDirectory));
}

SS_TEST(resolver_real_fs_loop_and_escape) {
    const std::string dir = makeTempDir("ss_guard_real_");
    const fs::path root_path(dir);
    try {
        fs::create_directory(root_path / "links");
        fs::create_symlink("loop_b", root_path / "loop_a");
        fs::create_symlink("loop_a", root_path / "loop_b");
        fs::create_symlink("../../../etc", root_path / "links" / "evil");

        PosixVfs vfs;
        DirHandle root = DirHandle::invalid();
        FileStat root_stat;
        int err = 0;
        SS_CHECK_EQ(vfs.openRoot(dir, root, root_stat, err), ScanStatus::Ok);
        DirHandleGuard guard(vfs, root);

        ResolveOutcome loop = resolveJailed(vfs, root, "loop_a");
        SS_CHECK_EQ(loop.status, ScanStatus::SymlinkLoop);

        ResolveOutcome escape = resolveJailed(vfs, root, "links/evil");
        SS_CHECK_EQ(escape.status, ScanStatus::SymlinkEscape);
    } catch (...) {
        removeTempDir(dir);
        throw;
    }
    removeTempDir(dir);
}
