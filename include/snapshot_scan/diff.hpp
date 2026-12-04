#pragma once

#include "snapshot_scan/types.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace ss {

enum class ChangeKind : std::uint8_t {
    Unchanged = 0,
    Added,
    Deleted,
    ContentChanged,
    MetadataChanged,
    HardlinkMigrated
};

const char* toString(ChangeKind kind);

struct DiffOptions {
    bool compare_mode = true;
    bool compare_uid_gid = true;
    bool compare_mtime = true;
    bool compare_symlink_target = true;
};

// Path-level classification for one root-relative path.
struct PathChange {
    ChangeKind kind = ChangeKind::Unchanged;
    std::string path;

    std::string old_class_id;
    std::string new_class_id;
    std::string old_primary;
    std::string new_primary;

    std::vector<std::string> changed_fields;
    std::string old_digest;
    std::string new_digest;
};

// Class-level hardlink graph transition for one (dev, ino) equivalence class.
enum class HardlinkClassChange : std::uint8_t {
    Appeared,
    Disappeared,
    PrimaryMigrated,
    TopologyChanged,
    RefcountChanged
};

const char* toString(HardlinkClassChange kind);

struct HardlinkChange {
    HardlinkClassChange kind = HardlinkClassChange::TopologyChanged;
    std::string class_id;
    DevId dev = 0;
    InoId ino = 0;

    std::string old_primary;
    std::string new_primary;

    std::uint32_t old_observed_links = 0;
    std::uint32_t new_observed_links = 0;
    std::uint32_t old_stat_nlink = 0;
    std::uint32_t new_stat_nlink = 0;

    std::vector<std::string> links_added;
    std::vector<std::string> links_removed;
    bool primary_migrated = false;
};

struct ChangeSet {
    std::vector<PathChange> path_changes;       // sorted by path, non-unchanged
    std::vector<HardlinkChange> hardlink_changes; // sorted by class id

    std::size_t added_count = 0;
    std::size_t deleted_count = 0;
    std::size_t content_changed_count = 0;
    std::size_t metadata_changed_count = 0;
    std::size_t hardlink_migrated_count = 0;

    bool identical = true;

    const PathChange* findPathChange(std::string_view path) const;
    const HardlinkChange* findClassChange(std::string_view class_id) const;

    std::string summary() const;
};

// Compare two manifests produced by scanTree(). The classifier is pure: it does
// not touch the filesystem or the VFS.
ChangeSet diffSnapshots(const Snapshot& old_snapshot,
                        const Snapshot& new_snapshot,
                        const DiffOptions& options = {});

} // namespace ss
