#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/hardlinks.hpp"
#include "snapshot_scan/sha256.hpp"
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/sim_vfs.hpp"

#include <filesystem>
#include <fstream>
#include <string>

using namespace ss;
using namespace ss_test;
namespace fs = std::filesystem;

SS_TEST(hardlink_equivalence_class_and_election) {
    SimVfs vfs;
    vfs.addFile("dir_b/zeta.txt", "content-z");
    vfs.addFile("dir_a/alpha.txt", "content-a");
    vfs.addHardlink("dir_a/alpha.txt", "dir_c/alpha-link.txt");
    vfs.addHardlink("dir_a/alpha.txt", "dir_a/alpha-copy.txt");
    vfs.addFile("solo.txt", "solo");

    ScanResult result = scanTree(vfs, "sim-root");
    SS_CHECK_EQ(result.status, ScanStatus::Ok);
    const Snapshot& snap = result.snapshot;

    // Directory inodes also consume (dev, ino) ids, so resolve the class via
    // the recorded entry rather than assuming a numeric inode.
    const FileEntry* alpha_entry = snap.findByPath("dir_a/alpha.txt");
    SS_CHECK_TRUE(alpha_entry != nullptr);
    const HardlinkClass* alpha =
        alpha_entry != nullptr ? snap.findClass(alpha_entry->class_id) : nullptr;
    SS_CHECK_TRUE(alpha != nullptr);
    if (alpha != nullptr) {
        SS_CHECK_EQ(alpha->observed_link_count, 3U);
        SS_CHECK_EQ(alpha->stat_nlink, 3U);
        SS_CHECK_TRUE(alpha->nlink_matches_observed);
        SS_CHECK_EQ(alpha->primary_path, std::string("dir_a/alpha-copy.txt"));
        // Lexicographic minimum among:
        // dir_a/alpha-copy.txt, dir_a/alpha.txt, dir_c/alpha-link.txt
        SS_CHECK_EQ(alpha->paths.size(), 3U);
        SS_CHECK_EQ(alpha->digest_hex, Sha256::hex(std::string_view("content-a")));
    }

    const FileEntry* primary = snap.findByPath("dir_a/alpha-copy.txt");
    SS_CHECK_TRUE(primary != nullptr);
    if (primary != nullptr) {
        SS_CHECK_TRUE(primary->is_primary);
        SS_CHECK_EQ(primary->primary_path, std::string("dir_a/alpha-copy.txt"));
        SS_CHECK_TRUE(primary->content_digest_available);
    }
    const FileEntry* link_ref = snap.findByPath("dir_c/alpha-link.txt");
    SS_CHECK_TRUE(link_ref != nullptr);
    if (link_ref != nullptr) {
        SS_CHECK_FALSE(link_ref->is_primary);
        SS_CHECK_EQ(link_ref->primary_path,
                     std::string("dir_a/alpha-copy.txt"));
        SS_CHECK_EQ(link_ref->class_id, alpha->id);
    }

    SS_CHECK_EQ(snap.report.hardlink_set_count, 1U);
    SS_CHECK_EQ(snap.report.hardlink_extra_link_count, 2U);
    // Entries: dir_b, dir_b/zeta.txt, dir_a, dir_a/alpha.txt (+2 aliases),
    // dir_c, dir_c/alpha-link.txt, dir_a/alpha-copy.txt, solo.txt -> 6 classes.
    SS_CHECK_EQ(snap.report.inode_class_count, 6U);
}

SS_TEST(hardlink_election_is_independent_of_traversal_order) {
    SimVfs vfs;
    // Create the would-be-primary path last; election is explicit ordering.
    vfs.addFile("z/last.txt", "x");
    vfs.addHardlink("z/last.txt", "a/first.txt");
    ScanResult result = scanTree(vfs, "root");
    const FileEntry* source = result.snapshot.findByPath("z/last.txt");
    SS_CHECK_TRUE(source != nullptr);
    const HardlinkClass* cls =
        source != nullptr ? result.snapshot.findClass(source->class_id) : nullptr;
    SS_CHECK_TRUE(cls != nullptr);
    if (cls != nullptr) {
        SS_CHECK_EQ(cls->primary_path, std::string("a/first.txt"));
        SS_CHECK_EQ(electPrimaryPath(cls->paths), std::string("a/first.txt"));
    }
}

SS_TEST(hardlink_refcount_tracks_link_deletion) {
    SimVfs vfs;
    vfs.addFile("p/primary.txt", "shared");
    vfs.addHardlink("p/primary.txt", "q/link1.txt");
    vfs.addHardlink("p/primary.txt", "r/link2.txt");

    ScanResult first = scanTree(vfs, "root");
    const FileEntry* primary_entry = first.snapshot.findByPath("p/primary.txt");
    SS_CHECK_TRUE(primary_entry != nullptr);
    const std::string class_id = primary_entry != nullptr
                                     ? primary_entry->class_id
                                     : std::string{};
    const HardlinkClass* cls1 = first.snapshot.findClass(class_id);
    SS_CHECK_TRUE(cls1 != nullptr);
    SS_CHECK_EQ(cls1->observed_link_count, 3U);
    SS_CHECK_EQ(cls1->stat_nlink, 3U);

    // Delete the elected primary (lexicographically p/primary.txt is smallest
    // among p/primary.txt, q/link1.txt, r/link2.txt? Compare "p/" vs "q/" vs
    // "r/": yes p is smallest). Election migrates to q/link1.txt.
    SS_CHECK_TRUE(vfs.removePath("p/primary.txt"));
    ScanResult second = scanTree(vfs, "root");
    const HardlinkClass* cls2 = second.snapshot.findClass(class_id);
    SS_CHECK_TRUE(cls2 != nullptr);
    if (cls2 != nullptr) {
        SS_CHECK_EQ(cls2->observed_link_count, 2U);
        SS_CHECK_EQ(cls2->stat_nlink, 2U);
        SS_CHECK_EQ(cls2->primary_path, std::string("q/link1.txt"));
    }

    // Remove every remaining link -> class disappears on next snapshot.
    SS_CHECK_TRUE(vfs.removePath("q/link1.txt"));
    SS_CHECK_TRUE(vfs.removePath("r/link2.txt"));
    ScanResult third = scanTree(vfs, "root");
    SS_CHECK_TRUE(third.snapshot.findClass(class_id) == nullptr);
    SS_CHECK_TRUE(third.snapshot.findByPath("q/link1.txt") == nullptr);
}

SS_TEST(hardlink_real_posix_end_to_end) {
    const std::string dir = makeTempDir("ss_hardlink_real_");
    const fs::path root(dir);
    try {
        fs::create_directories(root / "a");
        fs::create_directories(root / "b");
        {
            std::ofstream out(root / "a" / "shared.txt", std::ios::binary);
            out << "hardlink-content";
        }
        fs::create_hard_link(root / "a" / "shared.txt",
                             root / "b" / "alias.txt");

        PosixVfs vfs;
        ScanConfig config;
        ScanResult result = scanTree(vfs, dir, config);
        SS_CHECK_EQ(result.status, ScanStatus::Ok);
        const Snapshot& snap = result.snapshot;
        SS_CHECK_GE(snap.report.hardlink_set_count, 1U);

        const FileEntry* primary = snap.findByPath("a/shared.txt");
        const FileEntry* alias = snap.findByPath("b/alias.txt");
        SS_CHECK_TRUE(primary != nullptr && alias != nullptr);
        if (primary != nullptr && alias != nullptr) {
            SS_CHECK_EQ(primary->stat.dev, alias->stat.dev);
            SS_CHECK_EQ(primary->stat.ino, alias->stat.ino);
            SS_CHECK_EQ(primary->digest_hex,
                         Sha256::hex(std::string_view("hardlink-content")));
            SS_CHECK_EQ(primary->stat.nlink, 2U);
            const HardlinkClass* cls = snap.findClass(primary->stat.dev,
                                                       primary->stat.ino);
            SS_CHECK_TRUE(cls != nullptr);
            if (cls != nullptr) {
                SS_CHECK_EQ(cls->observed_link_count, 2U);
                // "a/shared.txt" < "b/alias.txt"
                SS_CHECK_EQ(cls->primary_path, std::string("a/shared.txt"));
            }
        }

        // Remove one link and rescan; reference count must drop to 1.
        fs::remove(root / "b" / "alias.txt");
        ScanResult second = scanTree(vfs, dir, config);
        const FileEntry* remaining = second.snapshot.findByPath("a/shared.txt");
        SS_CHECK_TRUE(remaining != nullptr);
        if (remaining != nullptr) {
            const HardlinkClass* cls =
                second.snapshot.findClass(remaining->stat.dev,
                                          remaining->stat.ino);
            SS_CHECK_TRUE(cls != nullptr);
            if (cls != nullptr) {
                SS_CHECK_EQ(cls->observed_link_count, 1U);
                SS_CHECK_EQ(cls->stat_nlink, 1U);
            }
        }
    } catch (...) {
        removeTempDir(dir);
        throw;
    }
    removeTempDir(dir);
}
