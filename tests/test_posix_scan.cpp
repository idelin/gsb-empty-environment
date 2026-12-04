#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/sha256.hpp"

#include <filesystem>
#include <fstream>
#include <string>

using namespace ss;
using namespace ss_test;
namespace fs = std::filesystem;

namespace {

void writeFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

} // namespace

SS_TEST(posix_scan_indexes_tree_digests_and_symlinks) {
    const std::string dir = makeTempDir("ss_posix_scan_");
    const fs::path root(dir);
    try {
        writeFile(root / "top.txt", "top-content");
        writeFile(root / "dir" / "nested" / "deep.txt", "deep-content");
        writeFile(root / "dir" / "other.bin", std::string("binary\0data", 11));
        fs::create_symlink("top.txt", root / "dir" / "relative_link");
        fs::create_symlink("/etc/hosts", root / "absolute_link");
        fs::create_symlink("loop_b", root / "loop_a");
        fs::create_symlink("loop_a", root / "loop_b");

        PosixVfs vfs;
        ScanConfig config;
        ScanResult result = scanTree(vfs, dir, config);
        SS_CHECK_EQ(result.status, ScanStatus::Ok);
        const Snapshot& snap = result.snapshot;
        SS_CHECK_TRUE(snap.report.completed);

        const FileEntry* top = snap.findByPath("top.txt");
        SS_CHECK_TRUE(top != nullptr && top->kind == EntryKind::Regular);
        if (top != nullptr) {
            SS_CHECK_EQ(top->digest_hex,
                         Sha256::hex(std::string_view("top-content")));
            SS_CHECK_EQ(top->stat.size, 11U);
        }
        const FileEntry* deep = snap.findByPath("dir/nested/deep.txt");
        SS_CHECK_TRUE(deep != nullptr);
        if (deep != nullptr) {
            SS_CHECK_EQ(deep->digest_hex,
                         Sha256::hex(std::string_view("deep-content")));
        }
        const FileEntry* bin = snap.findByPath("dir/other.bin");
        SS_CHECK_TRUE(bin != nullptr);
        if (bin != nullptr) {
            SS_CHECK_EQ(bin->digest_hex,
                         Sha256::hex(std::string("binary\0data", 11)));
        }

        const FileEntry* rel = snap.findByPath("dir/relative_link");
        SS_CHECK_TRUE(rel != nullptr && rel->kind == EntryKind::Symlink);
        if (rel != nullptr) SS_CHECK_EQ(rel->symlink_target, std::string("top.txt"));
        const FileEntry* abs = snap.findByPath("absolute_link");
        SS_CHECK_TRUE(abs != nullptr && abs->kind == EntryKind::Symlink);
        if (abs != nullptr) SS_CHECK_EQ(abs->symlink_target, std::string("/etc/hosts"));
        SS_CHECK_TRUE(snap.findByPath("loop_a") != nullptr);
        SS_CHECK_TRUE(snap.findByPath("loop_b") != nullptr);

        // Symlinks are leaves: nothing under a symlink path is traversed.
        SS_CHECK_TRUE(snap.findByPath("absolute_link/hosts") == nullptr);
        SS_CHECK_EQ(countAudit(snap, AuditCode::SymlinkNotTraversed), 4U);

        // Deterministic sorted paths.
        for (std::size_t i = 1; i < snap.entries.size(); ++i) {
            SS_CHECK_TRUE(snap.entries[i - 1].path < snap.entries[i].path);
        }

        const std::string report = formatReport(snap);
        SS_CHECK_TRUE(report.find("entries=") != std::string::npos);
    } catch (...) {
        removeTempDir(dir);
        throw;
    }
    removeTempDir(dir);
}

SS_TEST(posix_scan_does_not_follow_escape_symlink_to_outside) {
    const std::string dir = makeTempDir("ss_posix_escape_");
    const fs::path root(dir);
    const std::string outside = makeTempDir("ss_posix_outside_");
    try {
        writeFile(root / "legit.txt", "legit");
        writeFile(fs::path(outside) / "secret.txt", "secret-outside");
        fs::create_directory(root / "linkdir");
        fs::create_symlink(fs::path(outside).string(),
                            root / "linkdir" / "evil");

        PosixVfs vfs;
        ScanResult result = scanTree(vfs, dir);
        SS_CHECK_EQ(result.status, ScanStatus::Ok);
        const Snapshot& snap = result.snapshot;

        const FileEntry* evil = snap.findByPath("linkdir/evil");
        SS_CHECK_TRUE(evil != nullptr && evil->kind == EntryKind::Symlink);
        SS_CHECK_TRUE(evil != nullptr &&
                      evil->symlink_target.find("ss_posix_outside_") !=
                          std::string::npos);
        SS_CHECK_TRUE(snap.findByPath("linkdir/evil/secret.txt") == nullptr);
        SS_CHECK_TRUE(snap.findByPath("legit.txt") != nullptr);
        for (const FileEntry& entry : snap.entries) {
            SS_CHECK_TRUE(entry.path.find("secret") == std::string::npos);
        }
    } catch (...) {
        removeTempDir(dir);
        removeTempDir(outside);
        throw;
    }
    removeTempDir(dir);
    removeTempDir(outside);
}
