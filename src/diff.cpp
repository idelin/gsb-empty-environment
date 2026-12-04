#include "snapshot_scan/diff.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace ss {

const char* toString(ChangeKind kind) {
    switch (kind) {
    case ChangeKind::Unchanged: return "unchanged";
    case ChangeKind::Added: return "added";
    case ChangeKind::Deleted: return "deleted";
    case ChangeKind::ContentChanged: return "content_changed";
    case ChangeKind::MetadataChanged: return "metadata_changed";
    case ChangeKind::HardlinkMigrated: return "hardlink_migrated";
    }
    return "unknown";
}

const char* toString(HardlinkClassChange kind) {
    switch (kind) {
    case HardlinkClassChange::Appeared: return "class_appeared";
    case HardlinkClassChange::Disappeared: return "class_disappeared";
    case HardlinkClassChange::PrimaryMigrated: return "primary_migrated";
    case HardlinkClassChange::TopologyChanged: return "topology_changed";
    case HardlinkClassChange::RefcountChanged: return "refcount_changed";
    }
    return "unknown";
}

namespace {

std::vector<std::string> setDifference(const std::vector<std::string>& base,
                                       const std::vector<std::string>& other) {
    std::set<std::string> other_set(other.begin(), other.end());
    std::vector<std::string> result;
    for (const std::string& path : base) {
        if (other_set.find(path) == other_set.end()) {
            result.push_back(path);
        }
    }
    return result;
}

} // namespace

const PathChange* ChangeSet::findPathChange(std::string_view path) const {
    for (const PathChange& change : path_changes) {
        if (change.path == path) {
            return &change;
        }
    }
    return nullptr;
}

const HardlinkChange* ChangeSet::findClassChange(std::string_view class_id) const {
    for (const HardlinkChange& change : hardlink_changes) {
        if (change.class_id == class_id) {
            return &change;
        }
    }
    return nullptr;
}

std::string ChangeSet::summary() const {
    std::ostringstream out;
    out << "changes: added=" << added_count << " deleted=" << deleted_count
        << " content_changed=" << content_changed_count
        << " metadata_changed=" << metadata_changed_count
        << " hardlink_migrated=" << hardlink_migrated_count
        << " hardlink_classes=" << hardlink_changes.size()
        << (identical ? " (identical)" : "");
    return out.str();
}

ChangeSet diffSnapshots(const Snapshot& old_snapshot,
                        const Snapshot& new_snapshot,
                        const DiffOptions& options) {
    ChangeSet changes;

    std::unordered_map<std::string, const FileEntry*> old_by_path;
    std::unordered_map<std::string, const FileEntry*> new_by_path;
    old_by_path.reserve(old_snapshot.entries.size() * 2U + 1U);
    new_by_path.reserve(new_snapshot.entries.size() * 2U + 1U);
    for (const FileEntry& entry : old_snapshot.entries) {
        old_by_path.emplace(entry.path, &entry);
    }
    for (const FileEntry& entry : new_snapshot.entries) {
        new_by_path.emplace(entry.path, &entry);
    }

    std::unordered_map<std::string, const HardlinkClass*> old_by_class;
    std::unordered_map<std::string, const HardlinkClass*> new_by_class;
    for (const HardlinkClass& cls : old_snapshot.classes) {
        old_by_class.emplace(cls.id, &cls);
    }
    for (const HardlinkClass& cls : new_snapshot.classes) {
        new_by_class.emplace(cls.id, &cls);
    }

    // ---- class-level hardlink graph transitions -----------------------------
    std::vector<std::string> class_ids;
    class_ids.reserve(old_snapshot.classes.size() + new_snapshot.classes.size());
    for (const HardlinkClass& cls : old_snapshot.classes) {
        class_ids.push_back(cls.id);
    }
    for (const HardlinkClass& cls : new_snapshot.classes) {
        class_ids.push_back(cls.id);
    }
    std::sort(class_ids.begin(), class_ids.end());
    class_ids.erase(std::unique(class_ids.begin(), class_ids.end()),
                    class_ids.end());

    std::map<std::string, HardlinkChange> class_changes;
    for (const std::string& id : class_ids) {
        const HardlinkClass* old_cls = nullptr;
        const HardlinkClass* new_cls = nullptr;
        auto old_it = old_by_class.find(id);
        auto new_it = new_by_class.find(id);
        if (old_it != old_by_class.end()) {
            old_cls = old_it->second;
        }
        if (new_it != new_by_class.end()) {
            new_cls = new_it->second;
        }

        if (old_cls == nullptr && new_cls != nullptr) {
            HardlinkChange change;
            change.kind = HardlinkClassChange::Appeared;
            change.class_id = id;
            change.dev = new_cls->dev;
            change.ino = new_cls->ino;
            change.new_primary = new_cls->primary_path;
            change.new_observed_links = new_cls->observed_link_count;
            change.new_stat_nlink = new_cls->stat_nlink;
            change.links_added = new_cls->paths;
            class_changes.emplace(id, std::move(change));
            continue;
        }
        if (old_cls != nullptr && new_cls == nullptr) {
            HardlinkChange change;
            change.kind = HardlinkClassChange::Disappeared;
            change.class_id = id;
            change.dev = old_cls->dev;
            change.ino = old_cls->ino;
            change.old_primary = old_cls->primary_path;
            change.old_observed_links = old_cls->observed_link_count;
            change.old_stat_nlink = old_cls->stat_nlink;
            change.links_removed = old_cls->paths;
            class_changes.emplace(id, std::move(change));
            continue;
        }
        if (old_cls == nullptr || new_cls == nullptr) {
            continue;
        }

        HardlinkChange change;
        change.class_id = id;
        change.dev = new_cls->dev;
        change.ino = new_cls->ino;
        change.old_primary = old_cls->primary_path;
        change.new_primary = new_cls->primary_path;
        change.old_observed_links = old_cls->observed_link_count;
        change.new_observed_links = new_cls->observed_link_count;
        change.old_stat_nlink = old_cls->stat_nlink;
        change.new_stat_nlink = new_cls->stat_nlink;
        change.links_added = setDifference(new_cls->paths, old_cls->paths);
        change.links_removed = setDifference(old_cls->paths, new_cls->paths);
        change.primary_migrated = (old_cls->primary_path != new_cls->primary_path);

        const bool topology_changed =
            !change.links_added.empty() || !change.links_removed.empty();
        const bool count_changed =
            change.old_observed_links != change.new_observed_links ||
            change.old_stat_nlink != change.new_stat_nlink;

        if (change.primary_migrated) {
            change.kind = HardlinkClassChange::PrimaryMigrated;
        } else if (topology_changed) {
            change.kind = HardlinkClassChange::TopologyChanged;
        } else if (count_changed) {
            change.kind = HardlinkClassChange::RefcountChanged;
        } else {
            continue;
        }
        class_changes.emplace(id, std::move(change));
    }

    for (auto& [id, change] : class_changes) {
        changes.hardlink_changes.push_back(std::move(change));
    }

    // ---- path-level classification ------------------------------------------
    std::vector<std::string> paths;
    paths.reserve(old_snapshot.entries.size() + new_snapshot.entries.size());
    for (const FileEntry& entry : old_snapshot.entries) {
        paths.push_back(entry.path);
    }
    for (const FileEntry& entry : new_snapshot.entries) {
        paths.push_back(entry.path);
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

    for (const std::string& path : paths) {
        const FileEntry* old_entry = nullptr;
        const FileEntry* new_entry = nullptr;
        auto old_it = old_by_path.find(path);
        auto new_it = new_by_path.find(path);
        if (old_it != old_by_path.end()) {
            old_entry = old_it->second;
        }
        if (new_it != new_by_path.end()) {
            new_entry = new_it->second;
        }

        if (old_entry == nullptr && new_entry != nullptr) {
            PathChange change;
            change.kind = ChangeKind::Added;
            change.path = path;
            change.new_class_id = new_entry->class_id;
            change.new_primary = new_entry->primary_path;
            change.new_digest = new_entry->digest_hex;
            changes.path_changes.push_back(std::move(change));
            ++changes.added_count;
            continue;
        }
        if (old_entry != nullptr && new_entry == nullptr) {
            PathChange change;
            change.kind = ChangeKind::Deleted;
            change.path = path;
            change.old_class_id = old_entry->class_id;
            change.old_primary = old_entry->primary_path;
            change.old_digest = old_entry->digest_hex;
            changes.path_changes.push_back(std::move(change));
            ++changes.deleted_count;
            continue;
        }
        if (old_entry == nullptr || new_entry == nullptr) {
            continue;
        }

        PathChange change;
        change.path = path;
        change.old_class_id = old_entry->class_id;
        change.new_class_id = new_entry->class_id;
        change.old_primary = old_entry->primary_path;
        change.new_primary = new_entry->primary_path;
        change.old_digest = old_entry->digest_hex;
        change.new_digest = new_entry->digest_hex;

        bool content_changed = false;
        if (old_entry->kind == EntryKind::Regular &&
            new_entry->kind == EntryKind::Regular) {
            if (old_entry->content_digest_available &&
                new_entry->content_digest_available) {
                content_changed = (old_entry->digest_hex != new_entry->digest_hex);
            } else {
                content_changed =
                    (old_entry->stat.size != new_entry->stat.size) ||
                    (old_entry->stat.mtime.seconds !=
                     new_entry->stat.mtime.seconds) ||
                    (old_entry->stat.mtime.nanoseconds !=
                     new_entry->stat.mtime.nanoseconds);
            }
            if (content_changed) {
                change.changed_fields.push_back("content");
                if (old_entry->stat.dev != new_entry->stat.dev ||
                    old_entry->stat.ino != new_entry->stat.ino) {
                    change.changed_fields.push_back("inode");
                }
            }
        }

        if (!content_changed) {
            if (old_entry->kind != new_entry->kind) {
                change.changed_fields.push_back("type");
            }
            if (options.compare_mode && old_entry->stat.mode != new_entry->stat.mode) {
                change.changed_fields.push_back("mode");
            }
            if (options.compare_uid_gid &&
                (old_entry->stat.uid != new_entry->stat.uid ||
                 old_entry->stat.gid != new_entry->stat.gid)) {
                change.changed_fields.push_back("uid_gid");
            }
            if (old_entry->stat.size != new_entry->stat.size) {
                change.changed_fields.push_back("size");
            }
            if (options.compare_mtime &&
                (old_entry->stat.mtime.seconds != new_entry->stat.mtime.seconds ||
                 old_entry->stat.mtime.nanoseconds !=
                     new_entry->stat.mtime.nanoseconds)) {
                change.changed_fields.push_back("mtime");
            }
            if (options.compare_symlink_target &&
                old_entry->kind == EntryKind::Symlink &&
                new_entry->kind == EntryKind::Symlink &&
                old_entry->symlink_target != new_entry->symlink_target) {
                change.changed_fields.push_back("symlink_target");
            }
            // st_nlink is hardlink graph state and is tracked at class level
            // (HardlinkChange), not as per-path metadata drift.
        }

        const bool primary_role_flipped =
            (old_entry->is_primary != new_entry->is_primary);

        if (content_changed) {
            change.kind = ChangeKind::ContentChanged;
            ++changes.content_changed_count;
        } else if (primary_role_flipped) {
            change.kind = ChangeKind::HardlinkMigrated;
            change.changed_fields.push_back("primary_role");
            ++changes.hardlink_migrated_count;
        } else if (!change.changed_fields.empty()) {
            change.kind = ChangeKind::MetadataChanged;
            ++changes.metadata_changed_count;
        } else {
            continue;
        }
        changes.path_changes.push_back(std::move(change));
    }

    changes.identical =
        changes.path_changes.empty() && changes.hardlink_changes.empty();
    return changes;
}

} // namespace ss
