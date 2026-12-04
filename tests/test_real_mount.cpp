#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#include "snapshot_scan/mountinfo.hpp"
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"

#include <sys/mount.h>

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace ss;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) {
        std::printf("  ok: %s\n", message.c_str());
    } else {
        std::printf("  FAIL: %s\n", message.c_str());
        ++g_failures;
    }
}

void writeText(const fs::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

std::string tempBase() {
    std::string base;
    if (const char* tmpdir = std::getenv("TMPDIR"); tmpdir != nullptr && *tmpdir != '\0') {
        base = tmpdir;
    } else {
        base = fs::temp_directory_path().string();
    }
    const auto now = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return (fs::path(base) /
            ("ss_real_mount_" + std::to_string(static_cast<unsigned>(::getpid())) +
             "_" + std::to_string(now))).string();
}

std::size_t countAuditCode(const Snapshot& snapshot, AuditCode code) {
    std::size_t count = 0;
    for (const AuditEvent& event : snapshot.audit) {
        if (event.code == code) ++count;
    }
    return count;
}

} // namespace

int main() {
    const std::string base = tempBase();
    const fs::path base_path(base);
    const fs::path root = base_path / "root";
    const fs::path tfs = base_path / "tfs";
    const fs::path vproc = root / "vproc";
    const fs::path bind_tfs = root / "bind_tfs";
    const fs::path bind_same = root / "bind_same";
    const fs::path data = root / "data";

    std::error_code ec;
    fs::create_directories(root, ec);
    fs::create_directories(tfs, ec);
    fs::create_directories(vproc, ec);
    fs::create_directories(bind_tfs, ec);
    fs::create_directories(bind_same, ec);
    fs::create_directories(data, ec);

    writeText(root / "normal.txt", "normal-root-file");
    writeText(data / "secret.txt", "same-device-data");

    // Mount a tmpfs at base/tfs. Running under `unshare -m -r` this is allowed.
    if (::mount("tmpfs", tfs.string().c_str(), "tmpfs", 0, nullptr) != 0) {
        std::printf("SKIP: cannot mount tmpfs at %s (errno=%d): %s\n",
                    tfs.string().c_str(), errno, std::strerror(errno));
        fs::remove_all(base, ec);
        return 77;
    }
    std::vector<std::string> mounted = {tfs.string()};
    writeText(tfs / "marker_tfs.txt", "tmpfs-marker");

    if (::mount("tmpfs", vproc.string().c_str(), "tmpfs", 0, nullptr) != 0) {
        std::printf("FAIL: mount tmpfs on vproc errno=%d\n", errno);
        ::umount(tfs.string().c_str());
        fs::remove_all(base, ec);
        return 1;
    }
    mounted.push_back(vproc.string());
    writeText(vproc / "version", "virtual-proc\n");

    // Bind the foreign tmpfs onto a directory inside the root: st_dev changes.
    if (::mount(tfs.string().c_str(), bind_tfs.string().c_str(), nullptr,
                MS_BIND, nullptr) != 0) {
        std::printf("FAIL: bind mount tfs -> bind_tfs errno=%d\n", errno);
        for (auto it = mounted.rbegin(); it != mounted.rend(); ++it) {
            ::umount(it->c_str());
        }
        fs::remove_all(base, ec);
        return 1;
    }
    mounted.push_back(bind_tfs.string());

    // Bind a same-device directory onto root/bind_same: st_dev does NOT change,
    // only the mount table policy can isolate it.
    if (::mount(data.string().c_str(), bind_same.string().c_str(), nullptr,
                MS_BIND, nullptr) != 0) {
        std::printf("FAIL: bind mount data -> bind_same errno=%d\n", errno);
        for (auto it = mounted.rbegin(); it != mounted.rend(); ++it) {
            ::umount(it->c_str());
        }
        fs::remove_all(base, ec);
        return 1;
    }
    mounted.push_back(bind_same.string());

    int result_code = 0;
    try {
        ProcMountBoundary policy = ProcMountBoundary::loadFromProcSelf();
        std::printf("mountinfo entries visible: %zu\n", policy.mounts().size());
        check(policy.mounts().size() >= 3U, "mountinfo lists the new mounts");
        check(policy.isMountBoundary(root.string(), "bind_same"),
              "mount policy recognizes same-device bind at root/bind_same");
        check(policy.isMountBoundary(root.string(), "vproc"),
              "mount policy recognizes tmpfs at root/vproc");

        PosixVfs vfs;

        // ---- Scan with device rule + mount table policy --------------------
        ScanConfig cfg;
        cfg.mount_policy =
            std::make_shared<ProcMountBoundary>(std::move(policy));
        ScanResult blocked = scanTree(vfs, root.string(), cfg);
        check(blocked.status == ScanStatus::Ok, "policy scan completes Ok");
        const Snapshot& snap = blocked.snapshot;

        check(snap.findByPath("normal.txt") != nullptr, "normal file indexed");
        check(snap.findByPath("data/secret.txt") != nullptr,
              "same-device data file indexed");

        for (const char* boundary : {"vproc", "bind_tfs", "bind_same"}) {
            const FileEntry* entry = snap.findByPath(boundary);
            check(entry != nullptr && entry->descent_blocked,
                  std::string("boundary directory blocked: ") + boundary);
        }
        check(snap.findByPath("vproc/version") == nullptr,
              "foreign tmpfs (vproc) contents excluded");
        check(snap.findByPath("bind_tfs/marker_tfs.txt") == nullptr,
              "foreign bind of tmpfs (bind_tfs) contents excluded");
        check(snap.findByPath("bind_same/secret.txt") == nullptr,
              "same-device bind (bind_same) excluded via mount policy");

        check(countAuditCode(snap, AuditCode::CrossDeviceBoundary) >= 2U,
              "CrossDeviceBoundary audits for vproc + bind_tfs");
        check(countAuditCode(snap, AuditCode::MountPointBoundary) >= 1U,
              "MountPointBoundary audit for same-device bind_same");

        const FileEntry* vproc_entry = snap.findByPath("vproc");
        check(vproc_entry != nullptr && vproc_entry->stat.dev != snap.root_dev,
              "vproc carries foreign st_dev");

        // ---- Scan with only the st_dev rule ---------------------------------
        ScanConfig device_only;
        ScanResult open = scanTree(vfs, root.string(), device_only);
        check(open.status == ScanStatus::Ok, "device-only scan completes Ok");
        check(open.snapshot.findByPath("vproc/version") == nullptr,
              "device rule still truncates direct tmpfs");
        check(open.snapshot.findByPath("bind_tfs/marker_tfs.txt") == nullptr,
              "device rule truncates foreign-dev bind");
        const FileEntry* bind_alias =
            open.snapshot.findByPath("bind_same/secret.txt");
        const FileEntry* data_file =
            open.snapshot.findByPath("data/secret.txt");
        check(bind_alias != nullptr,
              "same-device bind is traversed without mount policy");
        check(data_file != nullptr && bind_alias != nullptr &&
                  data_file->class_id == bind_alias->class_id,
              "bind alias merges into same (dev,ino) class as source");
    } catch (const std::exception& error) {
        std::printf("FAIL: exception: %s\n", error.what());
        ++g_failures;
    }

    for (auto it = mounted.rbegin(); it != mounted.rend(); ++it) {
        if (::umount(it->c_str()) != 0) {
            std::printf("WARN: umount %s failed errno=%d\n", it->c_str(), errno);
        }
    }
    std::error_code remove_ec;
    fs::remove_all(base, remove_ec);

    if (g_failures != 0) {
        std::printf("real_mount_boundary: %d failure(s)\n", g_failures);
        result_code = 1;
    } else {
        std::printf("real_mount_boundary: all checks passed\n");
    }
    return result_code;
}
