#pragma once

#include "snapshot_scan/status.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

using DevId = std::uint64_t;
using InoId = std::uint64_t;

class IMountBoundaryPolicy;

enum class EntryKind : std::uint8_t {
    Regular = 0,
    Directory,
    Symlink,
    Fifo,
    Socket,
    CharDevice,
    BlockDevice,
    Unknown
};

const char* toString(EntryKind kind);

// Mirror of the POSIX timespec pair with explicit width types.
struct TimePoint {
    std::int64_t seconds = 0;
    std::uint32_t nanoseconds = 0;
};

// lstat/fstat-equivalent metadata. `mode` holds the full st_mode value.
struct FileStat {
    DevId dev = 0;
    InoId ino = 0;
    std::uint32_t mode = 0;
    std::uint32_t nlink = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::uint64_t size = 0;
    TimePoint atime{};
    TimePoint mtime{};
    TimePoint ctime{};

    bool isRegular() const;
    bool isDirectory() const;
    bool isSymlink() const;
};

// Tuning knobs for a scan. Defaults encode the safe-by-default posture.
struct ScanConfig {
    // Enforce the one-file-system rule: any child whose st_dev differs from
    // the root device is truncated and audited.
    bool one_file_system = true;

    // Maximum directory depth descended into (root directory is depth 0).
    std::uint32_t max_depth = 256;

    // Component and total logical path length guards (NAME_MAX/PATH_MAX).
    std::size_t max_name_bytes = 255;
    std::size_t max_path_bytes = 4096;

    // Symlink resolution budget for the explicit path guard / loop detector.
    std::size_t max_symlink_hops = 40;

    // Compute SHA-256 content references for regular files.
    bool hash_regular_files = true;

    // Emit an audit event for every directory symlink that is recorded but
    // deliberately not traversed.
    bool audit_symlinks = true;

    // Optional extra boundary policy (e.g. /proc/self/mountinfo) which also
    // catches same-device bind mounts that st_dev alone cannot distinguish.
    std::shared_ptr<IMountBoundaryPolicy> mount_policy;
};

struct ScanReport {
    ScanStatus terminal_status = ScanStatus::Ok;
    bool completed = false;

    std::uint64_t entry_count = 0;
    std::uint64_t directory_count = 0;
    std::uint64_t regular_count = 0;
    std::uint64_t symlink_count = 0;
    std::uint64_t other_count = 0;

    // Every distinct (dev, ino) observed gets an inode class; hardlink sets
    // are classes with more than one observed path.
    std::uint64_t inode_class_count = 0;
    std::uint64_t hardlink_set_count = 0;
    std::uint64_t hardlink_extra_link_count = 0;

    std::uint64_t audit_count = 0;
    std::uint64_t boundary_skip_count = 0;
    std::uint64_t race_rejection_count = 0;
    std::uint64_t race_mismatch_count = 0;
    std::uint64_t error_count = 0;
};

// One path-keyed record in the tree manifest. Hardlink graph fields are filled
// by the deterministic class merge pass after traversal.
struct FileEntry {
    std::string path; // root-relative, '/' separated, never starts with '/'
    std::string name; // basename component
    EntryKind kind = EntryKind::Unknown;
    FileStat stat;

    // Valid for EntryKind::Symlink (literal readlink target, never resolved).
    std::string symlink_target;

    // Content reference: lowercase hex SHA-256 of regular file bytes.
    std::string digest_hex;
    bool content_digest_available = false;

    // True when descent into this directory was intentionally blocked
    // (device boundary, mount policy, depth or length guard).
    bool descent_blocked = false;

    // Hardlink graph linkage.
    std::string class_id; // stable "dev=<d>|ino=<i>" key
    std::string primary_path;
    bool is_primary = false;
    std::uint32_t observed_link_count = 1;
};

// Equivalence class of all paths sharing one (st_dev, st_ino).
struct HardlinkClass {
    DevId dev = 0;
    InoId ino = 0;
    std::string id;
    EntryKind kind = EntryKind::Regular;

    // All observed paths, sorted bytewise ascending.
    std::vector<std::string> paths;

    // Deterministically elected primary (bytewise smallest path).
    std::string primary_path;

    // Reference counts: st_nlink from the inode versus paths observed here.
    std::uint32_t stat_nlink = 0;
    std::uint32_t observed_link_count = 0;
    bool nlink_matches_observed = true;

    // Content/metadata reference copied from the elected primary record.
    std::string digest_hex;
    std::uint64_t size = 0;
    FileStat primary_stat;
};

// Immutable-ish manifest produced by one scan. Entries are sorted by path and
// classes sorted by (dev, ino).
struct Snapshot {
    std::string root_label;
    DevId root_dev = 0;
    std::uint64_t sequence = 0;

    std::vector<FileEntry> entries;
    std::vector<HardlinkClass> classes;
    std::vector<AuditEvent> audit;
    ScanReport report;

    const FileEntry* findByPath(std::string_view path) const;
    const HardlinkClass* findClass(std::string_view id) const;
    const HardlinkClass* findClass(DevId dev, InoId ino) const;
};

struct ScanResult {
    ScanStatus status = ScanStatus::Ok;
    Snapshot snapshot;
};

// ---- path / identity helpers ------------------------------------------------

// Join a root-relative base with a single component using '/'.
std::string joinPath(std::string_view base, std::string_view name);

// Basename of a root-relative POSIX path.
std::string_view baseNameOf(std::string_view path);

// Stable textual identity for a (dev, ino) equivalence class.
std::string makeClassId(DevId dev, InoId ino);

// Classify a full st_mode value without touching the filesystem.
EntryKind kindFromMode(std::uint32_t mode);

// Best-effort mapping of an st_mode to a POSIX S_IFMT bit set for tests.
std::uint32_t posixFileTypeBits(EntryKind kind);

} // namespace ss
