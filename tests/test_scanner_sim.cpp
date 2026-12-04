#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/mount_policy.hpp"
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/sim_vfs.hpp"

#include <memory>
#include <cerrno>
#include <string>

using namespace ss;
using namespace ss_test;

namespace {

bool hasPath(const Snapshot& snapshot, const std::string& path) {
    return snapshot.findByPath(path) != nullptr;
}

void assertAllPathsRooted(const Snapshot& snapshot) {
    for (const FileEntry& entry : snapshot.entries) {
        SS_CHECK_FALSE(entry.path.empty());
        SS_CHECK_NE(entry.path.front(), '/');
        const PathParts parts = splitPath(entry.path);
        for (const std::string& component : parts.components) {
            SS_CHECK_NE(component, "..");
        }
    }
}

} // namespace

SS_TEST(scanner_truncates_foreign_device_mounts) {
    SimVfs vfs;
    vfs.addFile("normal.txt", "root-file");
    vfs.addFile("data/inside.txt", "inside-main");
    vfs.addMount("proc", kSimProcDev);
    vfs.addFile("proc/version", "Linux version", {}, kSimProcDev);
    vfs.addDirectory("proc/sys", kSimProcDev);
    vfs.addFile("proc/sys/kernel", "3", {}, kSimProcDev);
    vfs.addMount("sysfs", kSimSysfsDev);
    vfs.addFile("sysfs/class", "sys", {}, kSimSysfsDev);
    vfs.addMount("bindmount", kSimBindDev);
    vfs.addFile("bindmount/marker", "bind", {}, kSimBindDev);

    ScanResult result = scanTree(vfs, "sim-root");
    SS_CHECK_EQ(result.status, ScanStatus::Ok);
    const Snapshot& snap = result.snapshot;
    SS_CHECK_TRUE(snap.report.completed);

    SS_CHECK_TRUE(hasPath(snap, "normal.txt"));
    SS_CHECK_TRUE(hasPath(snap, "data/inside.txt"));
    for (const char* boundary : {"proc", "sysfs", "bindmount"}) {
        const FileEntry* entry = snap.findByPath(boundary);
        SS_CHECK_TRUE(entry != nullptr);
        if (entry != nullptr) {
            SS_CHECK_TRUE(entry->descent_blocked);
            SS_CHECK_NE(entry->stat.dev, snap.root_dev);
        }
        const AuditEvent* event = findAudit(snap, AuditCode::CrossDeviceBoundary,
                                            boundary);
        SS_CHECK_TRUE(event != nullptr);
        if (event != nullptr) {
            SS_CHECK_EQ(event->status, ScanStatus::CrossDeviceBoundary);
            SS_CHECK_TRUE(event->detail.find("st_dev") != std::string::npos);
        }
    }

    SS_CHECK_FALSE(hasPath(snap, "proc/version"));
    SS_CHECK_FALSE(hasPath(snap, "proc/sys/kernel"));
    SS_CHECK_FALSE(hasPath(snap, "sysfs/class"));
    SS_CHECK_FALSE(hasPath(snap, "bindmount/marker"));

    for (const FileEntry& entry : snap.entries) {
        if (!entry.descent_blocked) {
            SS_CHECK_EQ(entry.stat.dev, snap.root_dev);
        }
    }
    SS_CHECK_EQ(countAudit(snap, AuditCode::CrossDeviceBoundary), 3U);
    SS_CHECK_GE(snap.report.boundary_skip_count, 3U);
    assertAllPathsRooted(snap);
}

SS_TEST(scanner_mount_policy_catches_same_device_bind) {
    SimVfs vfs;
    vfs.addFile("data/secret.txt", "same-device-data");
    vfs.addDirectory("bind_same", kSimMainDev); // same-device bind mount point
    // A bind exposes the same inode graph; model the shared file identity.
    vfs.addHardlink("data/secret.txt", "bind_same/secret.txt");

    ScanConfig config;
    config.mount_policy =
        std::make_shared<InMemoryMountBoundary>(std::vector<std::string>{"bind_same"});
    ScanResult blocked = scanTree(vfs, "root", config);
    SS_CHECK_EQ(blocked.status, ScanStatus::Ok);
    SS_CHECK_TRUE(hasPath(blocked.snapshot, "bind_same"));
    SS_CHECK_FALSE(hasPath(blocked.snapshot, "bind_same/secret.txt"));
    SS_CHECK_TRUE(findAudit(blocked.snapshot, AuditCode::MountPointBoundary,
                            "bind_same") != nullptr);

    // Without the policy, st_dev alone cannot distinguish the bind: the tree
    // is traversed and the shared inode is merged as a hardlink-like alias.
    ScanConfig default_config;
    ScanResult open = scanTree(vfs, "root", default_config);
    SS_CHECK_TRUE(hasPath(open.snapshot, "bind_same/secret.txt"));
    const FileEntry* a = open.snapshot.findByPath("data/secret.txt");
    const FileEntry* b = open.snapshot.findByPath("bind_same/secret.txt");
    SS_CHECK_TRUE(a != nullptr && b != nullptr);
    if (a != nullptr && b != nullptr) {
        SS_CHECK_EQ(a->stat.dev, b->stat.dev);
        SS_CHECK_EQ(a->stat.ino, b->stat.ino);
    }
}

SS_TEST(race_swap_before_stat_is_indexed_as_symlink) {
    SimVfs vfs;
    vfs.addDirectory("victim");
    vfs.addFile("victim/real.txt", "inside-victim");
    vfs.addFile("keep.txt", "still-here");

    vfs.addHook(HookPoint::StatChild, "victim",
                [](SimVfs& v, const std::string&) {
                    SS_CHECK_TRUE(
                        v.replaceDirectoryWithSymlink("victim", "/outside/evil"));
                });

    ScanResult result = scanTree(vfs, "root");
    SS_CHECK_EQ(result.status, ScanStatus::Ok);
    const Snapshot& snap = result.snapshot;

    const FileEntry* victim = snap.findByPath("victim");
    SS_CHECK_TRUE(victim != nullptr);
    if (victim != nullptr) {
        SS_CHECK_EQ(victim->kind, EntryKind::Symlink);
        SS_CHECK_EQ(victim->symlink_target, std::string("/outside/evil"));
    }
    SS_CHECK_FALSE(hasPath(snap, "victim/real.txt"));
    SS_CHECK_TRUE(hasPath(snap, "keep.txt"));
    SS_CHECK_TRUE(findAudit(snap, AuditCode::SymlinkNotTraversed, "victim") != nullptr);
    SS_CHECK_EQ(countAudit(snap, AuditCode::RaceSymlinkHijack), 0U);
    SS_CHECK_EQ(vfs.hookFireCount(), 1U);
    assertAllPathsRooted(snap);
}

SS_TEST(race_swap_between_stat_and_open_is_rejected) {
    SimVfs vfs;
    vfs.addDirectory("attack");
    vfs.addFile("attack/real.txt", "inside-attack");
    vfs.addFile("keep.txt", "still-here");

    vfs.addHook(HookPoint::OpenChildDir, "attack",
                [](SimVfs& v, const std::string&) {
                    SS_CHECK_TRUE(
                        v.replaceDirectoryWithSymlink("attack", "/outside/escape"));
                });

    ScanResult result = scanTree(vfs, "root");
    SS_CHECK_EQ(result.status, ScanStatus::Ok);
    const Snapshot& snap = result.snapshot;

    const AuditEvent* race =
        findAudit(snap, AuditCode::RaceSymlinkHijack, "attack");
    SS_CHECK_TRUE(race != nullptr);
    if (race != nullptr) {
        SS_CHECK_EQ(race->status, ScanStatus::RaceRejected);
        SS_CHECK_EQ(race->errno_value, ELOOP);
    }
    SS_CHECK_EQ(snap.report.race_rejection_count, 1U);
    SS_CHECK_FALSE(hasPath(snap, "attack"));
    SS_CHECK_FALSE(hasPath(snap, "attack/real.txt"));
    SS_CHECK_TRUE(hasPath(snap, "keep.txt"));
    SS_CHECK_EQ(vfs.hookFireCount(), 1U);
    assertAllPathsRooted(snap);

    // After the attack the simulated tree really is a symlink now; a second
    // scan indexes it as a leaf instead of recursing.
    ScanResult second = scanTree(vfs, "root");
    const FileEntry* attack = second.snapshot.findByPath("attack");
    SS_CHECK_TRUE(attack != nullptr && attack->kind == EntryKind::Symlink);
    SS_CHECK_EQ(attack->symlink_target, std::string("/outside/escape"));
}

SS_TEST(scanner_depth_and_name_guards) {
    SimVfs vfs;
    vfs.addDirectory("a/b/c");
    vfs.addFile("a/b/c/deep.txt", "deep");
    const std::string long_name(300, 'z');
    vfs.addFile(long_name, "x");

    ScanConfig config;
    config.max_depth = 1U;
    ScanResult result = scanTree(vfs, "root", config);
    const Snapshot& snap = result.snapshot;

    SS_CHECK_TRUE(hasPath(snap, "a"));
    const FileEntry* blocked_b = snap.findByPath("a/b");
    SS_CHECK_TRUE(blocked_b != nullptr && blocked_b->descent_blocked);
    SS_CHECK_FALSE(hasPath(snap, "a/b/c"));
    SS_CHECK_FALSE(hasPath(snap, "a/b/c/deep.txt"));
    SS_CHECK_TRUE(findAudit(snap, AuditCode::PathTooDeep, "a/b") != nullptr);
    SS_CHECK_TRUE(findAudit(snap, AuditCode::NameTooLong, long_name) != nullptr);
    SS_CHECK_FALSE(hasPath(snap, long_name));
}

SS_TEST(scanner_records_symlink_loops_without_recursion) {
    SimVfs vfs;
    vfs.addSymlink("loop_a", "loop_b");
    vfs.addSymlink("loop_b", "loop_a");
    vfs.addSymlink("outside_link", "/etc/hosts");
    vfs.addFile("real.txt", "ok");

    ScanResult result = scanTree(vfs, "root");
    SS_CHECK_EQ(result.status, ScanStatus::Ok);
    const Snapshot& snap = result.snapshot;
    SS_CHECK_EQ(snap.report.symlink_count, 3U);
    SS_CHECK_EQ(countAudit(snap, AuditCode::SymlinkNotTraversed), 3U);
    const FileEntry* link = snap.findByPath("outside_link");
    SS_CHECK_TRUE(link != nullptr && link->kind == EntryKind::Symlink);
    if (link != nullptr) {
        SS_CHECK_EQ(link->symlink_target, std::string("/etc/hosts"));
    }
    SS_CHECK_TRUE(hasPath(snap, "real.txt"));
}

SS_TEST(scanner_is_deterministic_across_runs) {
    SimVfs vfs;
    vfs.addFile("z/file.txt", "z");
    vfs.addFile("a/file.txt", "a");
    vfs.addHardlink("a/file.txt", "m/link.txt");
    vfs.addSymlink("link", "a/file.txt");
    vfs.addMount("mnt", kSimProcDev);

    ScanResult first = scanTree(vfs, "root");
    ScanResult second = scanTree(vfs, "root");
    SS_CHECK_EQ(first.snapshot.entries.size(), second.snapshot.entries.size());
    for (std::size_t i = 0; i < first.snapshot.entries.size(); ++i) {
        SS_CHECK_EQ(first.snapshot.entries[i].path,
                     second.snapshot.entries[i].path);
        SS_CHECK_EQ(first.snapshot.entries[i].digest_hex,
                     second.snapshot.entries[i].digest_hex);
        SS_CHECK_EQ(first.snapshot.entries[i].primary_path,
                     second.snapshot.entries[i].primary_path);
    }
    SS_CHECK_EQ(first.snapshot.classes.size(), second.snapshot.classes.size());
    for (std::size_t i = 0; i < first.snapshot.classes.size(); ++i) {
        SS_CHECK_EQ(first.snapshot.classes[i].primary_path,
                     second.snapshot.classes[i].primary_path);
        SS_CHECK_EQ(first.snapshot.classes[i].paths,
                     second.snapshot.classes[i].paths);
    }
}

SS_TEST(scanner_reports_root_open_failure) {
    PosixVfs vfs;
    ScanResult result = scanTree(vfs, "/nonexistent/ss-root-does-not-exist");
    SS_CHECK_NE(result.status, ScanStatus::Ok);
    SS_CHECK_FALSE(result.snapshot.report.completed);
    SS_CHECK_TRUE(findAudit(result.snapshot, AuditCode::RootOpened) != nullptr);
}
