#pragma once

#include "snapshot_scan/status.hpp"
#include "snapshot_scan/vfs.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace ss {

struct ResolveOptions {
    std::size_t max_name_bytes = 255;
    std::size_t max_path_bytes = 4096;
    std::size_t max_symlink_hops = 40;

    // Jail semantics: a leading '/' on a symlink target (or input path) is
    // interpreted relative to the anchored root instead of the host VFS root.
    // This guarantees every resolution stays deadlocked under the scan root.
    bool jail_absolute = true;
};

struct ResolveTrace {
    std::vector<std::string> visited_components;
    std::vector<AuditEvent> events;
    std::size_t symlink_hops = 0;
};

struct ResolveOutcome {
    ScanStatus status = ScanStatus::Ok;
    std::string normalized_path; // root-relative normalized target on success
    ResolveTrace trace;

    // Valid (caller closes via DirHandleGuard) when the final node is a
    // directory; invalid when the final node is a non-directory or on failure.
    DirHandle final_directory = DirHandle::invalid();
    FileStat final_stat;
    bool final_is_directory = false;
};

// Component-by-component resolution anchored at `root`. Symlinks are expanded
// with cycle and hop-budget detection; every '..' that would cross the root is
// rejected with SymlinkEscape. Length violations return NameTooLong /
// PathTooLong. All directory handles opened during resolution are released
// except the transferred `final_directory`.
ResolveOutcome resolveJailed(IVfs& vfs, DirHandle root, std::string_view path,
                             const ResolveOptions& options = {});

// Convenience predicate used by tests and by higher-level restore checks.
bool isPathContained(std::string_view normalized_relative_path);

} // namespace ss
