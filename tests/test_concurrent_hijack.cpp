#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/paths.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace ss;
using namespace ss_test;
namespace fs = std::filesystem;

namespace {

void writeText(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

} // namespace

SS_TEST(concurrent_symlink_hijack_never_escapes_root) {
    const std::string base = makeTempDir("ss_hijack_concurrent_");
    const fs::path base_path(base);
    const fs::path root = base_path / "root";
    const fs::path outside = base_path / "outside";

    try {
        fs::create_directories(root / "victim");
        fs::create_directories(root / "keep");
        fs::create_directories(outside);
        writeText(root / "victim" / "real1.txt", "victim-real-1");
        writeText(root / "victim" / "real2.txt", "victim-real-2");
        writeText(root / "keep" / "keep.txt", "keep-content");
        writeText(outside / "secret.txt", "outside-secret");

        const fs::path victim = root / "victim";
        const fs::path hidden = root / "victim_hidden";

        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> swap_count{0};

        std::thread attacker([&]() {
            bool currently_directory = true;
            while (!stop.load(std::memory_order_relaxed)) {
                std::error_code ec;
                if (currently_directory) {
                    fs::rename(victim, hidden, ec);
                    if (!ec) {
                        fs::create_symlink(outside, victim, ec);
                        currently_directory = false;
                        ++swap_count;
                    }
                } else {
                    fs::remove(victim, ec); // removes the symlink itself
                    fs::rename(hidden, victim, ec);
                    currently_directory = true;
                    ++swap_count;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

        PosixVfs vfs;
        ScanConfig config;
        config.hash_regular_files = true;
        config.audit_symlinks = true;

        std::uint64_t scans = 0;
        std::uint64_t symlink_observations = 0;
        std::uint64_t race_rejections = 0;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);

        while (std::chrono::steady_clock::now() < deadline) {
            ScanResult result = scanTree(vfs, root.string(), config);
            SS_CHECK_EQ(result.status, ScanStatus::Ok);
            const Snapshot& snap = result.snapshot;

            for (const FileEntry& entry : snap.entries) {
                SS_CHECK_NE(entry.path.front(), '/');
                SS_CHECK_TRUE(entry.path.find("secret") == std::string::npos);
                SS_CHECK_TRUE(entry.path.find("outside") == std::string::npos);
                const PathParts parts = splitPath(entry.path);
                for (const std::string& component : parts.components) {
                    SS_CHECK_NE(component, "..");
                }
            }
            for (const AuditEvent& event : snap.audit) {
                SS_CHECK_TRUE(event.path.find("secret") == std::string::npos);
            }
            symlink_observations += countAudit(snap, AuditCode::SymlinkNotTraversed);
            race_rejections += snap.report.race_rejection_count;
            ++scans;
        }

        stop.store(true, std::memory_order_relaxed);
        attacker.join();

        // Normalize to the stable real-directory state before the final check.
        std::error_code ec;
        if (fs::is_symlink(victim, ec)) {
            fs::remove(victim, ec);
            fs::rename(hidden, victim, ec);
        } else if (fs::exists(hidden, ec)) {
            fs::rename(hidden, victim, ec);
        }
        SS_CHECK_TRUE(fs::is_directory(victim));

        ScanResult final_result = scanTree(vfs, root.string(), config);
        SS_CHECK_EQ(final_result.status, ScanStatus::Ok);
        const Snapshot& final_snap = final_result.snapshot;
        SS_CHECK_TRUE(final_snap.findByPath("victim/real1.txt") != nullptr);
        SS_CHECK_TRUE(final_snap.findByPath("victim/real2.txt") != nullptr);
        SS_CHECK_TRUE(final_snap.findByPath("keep/keep.txt") != nullptr);
        SS_CHECK_TRUE(final_snap.findByPath("victim/secret.txt") == nullptr);

        std::printf("  [hijack-soak] scans=%llu swaps=%llu "
                    "symlink_audits=%llu race_rejections=%llu\n",
                    static_cast<unsigned long long>(scans),
                    static_cast<unsigned long long>(swap_count.load()),
                    static_cast<unsigned long long>(symlink_observations),
                    static_cast<unsigned long long>(race_rejections));
        SS_CHECK_GT(swap_count.load(), 5U);
        SS_CHECK_GT(scans, 0U);
    } catch (...) {
        removeTempDir(base);
        throw;
    }
    removeTempDir(base);
}
