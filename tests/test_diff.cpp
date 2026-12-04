#include "test_framework.hpp"
#include "test_util.hpp"

#include "snapshot_scan/diff.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/sha256.hpp"
#include "snapshot_scan/sim_vfs.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>

using namespace ss;
using namespace ss_test;

namespace {

// ---- Independent oracle model derived directly from SimVfs ground truth ----

struct OEntry {
    std::string path;
    DevId dev = 0;
    InoId ino = 0;
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::int64_t mtime_sec = 0;
    std::uint32_t mtime_nsec = 0;
    std::string digest;
    std::string target;
    EntryKind kind = EntryKind::Unknown;
};

struct OModel {
    std::map<std::string, OEntry> entries;
    std::map<std::string, std::vector<std::string>> classes;
};

OModel walkOracle(const SimVfs& vfs) {
    OModel model;
    std::function<void(const SimNode&, const std::string&)> walk =
        [&](const SimNode& node, const std::string& prefix) {
            for (const auto& [name, child] : node.children) {
                const std::string path =
                    prefix.empty() ? name : prefix + "/" + name;
                OEntry entry;
                entry.path = path;
                entry.dev = child->inode->stat.dev;
                entry.ino = child->inode->stat.ino;
                entry.mode = child->inode->stat.mode;
                entry.uid = child->inode->stat.uid;
                entry.gid = child->inode->stat.gid;
                entry.mtime_sec = child->inode->stat.mtime.seconds;
                entry.mtime_nsec = child->inode->stat.mtime.nanoseconds;
                entry.kind = kindFromMode(entry.mode);
                if (entry.kind == EntryKind::Regular) {
                    entry.digest = Sha256::hex(child->inode->content);
                } else if (entry.kind == EntryKind::Symlink) {
                    entry.target = child->inode->target;
                }
                model.entries[path] = entry;
                model.classes[makeClassId(entry.dev, entry.ino)].push_back(path);
                if (entry.kind == EntryKind::Directory) {
                    walk(*child, path);
                }
            }
        };
    walk(*vfs.rootNode(), std::string{});
    for (auto& [id, paths] : model.classes) {
        std::sort(paths.begin(), paths.end());
        (void)id;
    }
    return model;
}

enum class OChangeKind { Added, Deleted, Content, Metadata, Hardlink };

struct OExpected {
    std::map<std::string, OChangeKind> path_kind;
    std::map<std::string, std::pair<std::string, std::string>> primary_migration;
    std::set<std::string> class_appeared;
    std::set<std::string> class_disappeared;
};

std::string oraclePrimary(const OModel& model, const std::string& class_id) {
    auto it = model.classes.find(class_id);
    if (it == model.classes.end() || it->second.empty()) {
        return {};
    }
    return *std::min_element(it->second.begin(), it->second.end());
}

OExpected oracleDiff(const OModel& old_model, const OModel& new_model) {
    OExpected expected;
    std::set<std::string> paths;
    for (const auto& [path, entry] : old_model.entries) paths.insert(path);
    for (const auto& [path, entry] : new_model.entries) paths.insert(path);

    for (const std::string& path : paths) {
        auto old_it = old_model.entries.find(path);
        auto new_it = new_model.entries.find(path);
        if (old_it == old_model.entries.end()) {
            expected.path_kind[path] = OChangeKind::Added;
            continue;
        }
        if (new_it == new_model.entries.end()) {
            expected.path_kind[path] = OChangeKind::Deleted;
            continue;
        }
        const OEntry& old_entry = old_it->second;
        const OEntry& new_entry = new_it->second;
        const std::string old_id = makeClassId(old_entry.dev, old_entry.ino);
        const std::string new_id = makeClassId(new_entry.dev, new_entry.ino);
        const std::string old_primary = oraclePrimary(old_model, old_id);
        const std::string new_primary = oraclePrimary(new_model, new_id);
        const bool role_flipped =
            ((old_primary == path) != (new_primary == path));

        bool content_changed = false;
        if (old_entry.kind == EntryKind::Regular &&
            new_entry.kind == EntryKind::Regular) {
            content_changed = (old_entry.digest != new_entry.digest);
        }
        bool metadata_changed =
            old_entry.mode != new_entry.mode ||
            old_entry.uid != new_entry.uid ||
            old_entry.gid != new_entry.gid ||
            old_entry.mtime_sec != new_entry.mtime_sec ||
            old_entry.mtime_nsec != new_entry.mtime_nsec ||
            old_entry.target != new_entry.target;

        if (content_changed) {
            expected.path_kind[path] = OChangeKind::Content;
        } else if (role_flipped) {
            expected.path_kind[path] = OChangeKind::Hardlink;
        } else if (metadata_changed) {
            expected.path_kind[path] = OChangeKind::Metadata;
        }
    }

    std::set<std::string> class_ids;
    for (const auto& [id, paths] : old_model.classes) class_ids.insert(id);
    for (const auto& [id, paths] : new_model.classes) class_ids.insert(id);
    for (const std::string& id : class_ids) {
        const bool in_old = old_model.classes.find(id) != old_model.classes.end();
        const bool in_new = new_model.classes.find(id) != new_model.classes.end();
        if (!in_old && in_new) {
            expected.class_appeared.insert(id);
        } else if (in_old && !in_new) {
            expected.class_disappeared.insert(id);
        } else if (in_old && in_new) {
            const std::string op = oraclePrimary(old_model, id);
            const std::string np = oraclePrimary(new_model, id);
            if (op != np) {
                expected.primary_migration[id] = {op, np};
            }
        }
    }
    return expected;
}

void assertChangeMatchesOracle(const ChangeSet& actual, const OExpected& expected) {
    std::map<std::string, ChangeKind> actual_kinds;
    for (const PathChange& change : actual.path_changes) {
        actual_kinds[change.path] = change.kind;
    }

    for (const auto& [path, expected_kind] : expected.path_kind) {
        auto it = actual_kinds.find(path);
        SS_CHECK_TRUE(it != actual_kinds.end());
        if (it == actual_kinds.end()) continue;
        const ChangeKind actual_kind = it->second;
        switch (expected_kind) {
        case OChangeKind::Added:
            SS_CHECK_EQ(actual_kind, ChangeKind::Added);
            break;
        case OChangeKind::Deleted:
            SS_CHECK_EQ(actual_kind, ChangeKind::Deleted);
            break;
        case OChangeKind::Content:
            SS_CHECK_EQ(actual_kind, ChangeKind::ContentChanged);
            break;
        case OChangeKind::Metadata:
            SS_CHECK_EQ(actual_kind, ChangeKind::MetadataChanged);
            break;
        case OChangeKind::Hardlink:
            SS_CHECK_EQ(actual_kind, ChangeKind::HardlinkMigrated);
            break;
        }
    }

    // Library must not emit changes the oracle considers unchanged.
    for (const PathChange& change : actual.path_changes) {
        auto it = expected.path_kind.find(change.path);
        SS_CHECK_TRUE(it != expected.path_kind.end());
    }

    const auto count_kind = [&](OChangeKind kind) -> std::size_t {
        return static_cast<std::size_t>(std::count_if(
            expected.path_kind.begin(), expected.path_kind.end(),
            [kind](const auto& kv) { return kv.second == kind; }));
    };
    SS_CHECK_EQ(actual.added_count, count_kind(OChangeKind::Added));
    SS_CHECK_EQ(actual.deleted_count, count_kind(OChangeKind::Deleted));
    SS_CHECK_EQ(actual.content_changed_count, count_kind(OChangeKind::Content));
    SS_CHECK_EQ(actual.metadata_changed_count,
                 count_kind(OChangeKind::Metadata));
    SS_CHECK_EQ(actual.hardlink_migrated_count,
                 count_kind(OChangeKind::Hardlink));

    std::set<std::string> actual_migrated_ids;
    std::set<std::string> actual_appeared;
    std::set<std::string> actual_disappeared;
    std::map<std::string, std::pair<std::string, std::string>> actual_primary;
    for (const HardlinkChange& hc : actual.hardlink_changes) {
        if (hc.kind == HardlinkClassChange::PrimaryMigrated) {
            actual_migrated_ids.insert(hc.class_id);
            actual_primary[hc.class_id] = {hc.old_primary, hc.new_primary};
        } else if (hc.kind == HardlinkClassChange::Appeared) {
            actual_appeared.insert(hc.class_id);
        } else if (hc.kind == HardlinkClassChange::Disappeared) {
            actual_disappeared.insert(hc.class_id);
        }
    }
    std::set<std::string> expected_migrated_ids;
    for (const auto& [id, primaries] : expected.primary_migration) {
        expected_migrated_ids.insert(id);
        auto it = actual_primary.find(id);
        SS_CHECK_TRUE(it != actual_primary.end());
        if (it != actual_primary.end()) {
            SS_CHECK_EQ(it->second.first, primaries.first);
            SS_CHECK_EQ(it->second.second, primaries.second);
        }
    }
    SS_CHECK_EQ(actual_migrated_ids, expected_migrated_ids);
    SS_CHECK_EQ(actual_appeared, expected.class_appeared);
    SS_CHECK_EQ(actual_disappeared, expected.class_disappeared);
}

// ---- Deterministic cross add/delete hardlink scenario ----------------------

void buildScenarioA(SimVfs& vfs) {
    vfs.addFile("keep/unchanged.txt", "same-content");
    vfs.addFile("hl/primary.txt", "shared-hardlink");
    vfs.addHardlink("hl/primary.txt", "hl2/alias.txt");
    vfs.addFile("content/file.txt", "v1");
    SimFileOptions mode_opts;
    mode_opts.mode = 0644U;
    vfs.addFile("meta/mode.txt", "meta", mode_opts);
    SimFileOptions owner_opts;
    owner_opts.uid = 1000U;
    owner_opts.gid = 1000U;
    vfs.addFile("meta/owner.txt", "owner", owner_opts);
    vfs.addFile("meta/time.txt", "time");
    vfs.addFile("gone/remove.txt", "remove-me");
    vfs.addSymlink("sym/link", "target-one");
}

} // namespace

SS_TEST(diff_deterministic_hardlink_migration_and_categories) {
    SimVfs vfs;
    buildScenarioA(vfs);
    Snapshot snap_a = scanTree(vfs, "root").snapshot;

    vfs.addFile("added/new.txt", "brand-new");
    vfs.modifyContent("content/file.txt", "v2-changed", 1700000200LL);
    vfs.chmodPath("meta/mode.txt", 0600U);
    vfs.chownPath("meta/owner.txt", 1001U, 1000U);
    vfs.touchMtime("meta/time.txt", 1700000300LL);
    vfs.removePath("gone/remove.txt");
    vfs.removePath("hl/primary.txt"); // elected primary removed -> migration
    vfs.addHardlink("hl2/alias.txt", "hl3/newalias.txt");
    vfs.replaceSymlinkTarget("sym/link", "target-two");

    Snapshot snap_b = scanTree(vfs, "root").snapshot;
    ChangeSet changes = diffSnapshots(snap_a, snap_b);

    SS_CHECK_FALSE(changes.identical);
    // New paths include the two created parent directories as well.
    SS_CHECK_EQ(changes.added_count, 4U);
    SS_CHECK_EQ(changes.deleted_count, 2U);
    SS_CHECK_EQ(changes.content_changed_count, 1U);
    SS_CHECK_EQ(changes.metadata_changed_count, 4U);
    SS_CHECK_EQ(changes.hardlink_migrated_count, 1U);

    SS_CHECK_EQ(changes.findPathChange("added")->kind, ChangeKind::Added);
    SS_CHECK_EQ(changes.findPathChange("added/new.txt")->kind, ChangeKind::Added);
    SS_CHECK_EQ(changes.findPathChange("hl3")->kind, ChangeKind::Added);
    SS_CHECK_EQ(changes.findPathChange("hl3/newalias.txt")->kind, ChangeKind::Added);
    SS_CHECK_EQ(changes.findPathChange("gone/remove.txt")->kind, ChangeKind::Deleted);
    SS_CHECK_EQ(changes.findPathChange("hl/primary.txt")->kind, ChangeKind::Deleted);
    const PathChange* content = changes.findPathChange("content/file.txt");
    SS_CHECK_TRUE(content != nullptr && content->kind == ChangeKind::ContentChanged);
    SS_CHECK_TRUE(content != nullptr &&
                  std::find(content->changed_fields.begin(),
                            content->changed_fields.end(),
                            "content") != content->changed_fields.end());
    SS_CHECK_EQ(changes.findPathChange("meta/mode.txt")->kind,
                 ChangeKind::MetadataChanged);
    SS_CHECK_EQ(changes.findPathChange("meta/owner.txt")->kind,
                 ChangeKind::MetadataChanged);
    SS_CHECK_EQ(changes.findPathChange("meta/time.txt")->kind,
                 ChangeKind::MetadataChanged);
    const PathChange* sym = changes.findPathChange("sym/link");
    SS_CHECK_TRUE(sym != nullptr && sym->kind == ChangeKind::MetadataChanged);
    SS_CHECK_TRUE(sym != nullptr &&
                  std::find(sym->changed_fields.begin(), sym->changed_fields.end(),
                            "symlink_target") != sym->changed_fields.end());

    const PathChange* promoted = changes.findPathChange("hl2/alias.txt");
    SS_CHECK_TRUE(promoted != nullptr &&
                  promoted->kind == ChangeKind::HardlinkMigrated);
    SS_CHECK_EQ(promoted->old_primary, std::string("hl/primary.txt"));
    SS_CHECK_EQ(promoted->new_primary, std::string("hl2/alias.txt"));

    const FileEntry* hl_entry_a = snap_a.findByPath("hl/primary.txt");
    SS_CHECK_TRUE(hl_entry_a != nullptr);
    const HardlinkChange* hc =
        changes.findClassChange(hl_entry_a->class_id);
    SS_CHECK_TRUE(hc != nullptr);
    if (hc != nullptr) {
        SS_CHECK_EQ(hc->kind, HardlinkClassChange::PrimaryMigrated);
        SS_CHECK_TRUE(hc->primary_migrated);
        SS_CHECK_EQ(hc->old_primary, std::string("hl/primary.txt"));
        SS_CHECK_EQ(hc->new_primary, std::string("hl2/alias.txt"));
        SS_CHECK_EQ(hc->old_observed_links, 2U);
        SS_CHECK_EQ(hc->new_observed_links, 2U);
        SS_CHECK_EQ(hc->old_stat_nlink, 2U);
        SS_CHECK_EQ(hc->new_stat_nlink, 2U);
        SS_CHECK_TRUE(std::find(hc->links_removed.begin(),
                               hc->links_removed.end(),
                               "hl/primary.txt") != hc->links_removed.end());
        SS_CHECK_TRUE(std::find(hc->links_added.begin(),
                                hc->links_added.end(),
                                "hl3/newalias.txt") != hc->links_added.end());
    }

    const FileEntry* gone_entry = snap_a.findByPath("gone/remove.txt");
    SS_CHECK_TRUE(gone_entry != nullptr);
    const HardlinkChange* disappeared =
        changes.findClassChange(gone_entry->class_id);
    SS_CHECK_TRUE(disappeared != nullptr &&
                   disappeared->kind == HardlinkClassChange::Disappeared);

    // Diffing a snapshot against itself is always identical.
    ChangeSet self_diff = diffSnapshots(snap_b, snap_b);
    SS_CHECK_TRUE(self_diff.identical);
    SS_CHECK_EQ(self_diff.path_changes.size(), 0U);
}

SS_TEST(diff_randomized_hardlink_cross_ops_against_oracle) {
    for (unsigned int seed = 1U; seed <= 40U; ++seed) {
        std::mt19937 rng(seed * 2654435761U);
        SimVfs vfs;

        // Stable directory scaffolding.
        for (int d = 0; d < 5; ++d) {
            vfs.addDirectory("d" + std::to_string(d));
        }

        std::uint64_t file_counter = 0;
        auto uniquePath = [&](const std::string& prefix) {
            const int dir = static_cast<int>(rng() % 5U);
            return "d" + std::to_string(dir) + "/" + prefix +
                   std::to_string(file_counter++);
        };

        // Initial random forest with plenty of hardlinks.
        for (int i = 0; i < 40; ++i) {
            const std::string path = uniquePath("f_");
            const std::string content = "seed-" + std::to_string(seed) +
                                        "-content-" + std::to_string(i);
            vfs.addFile(path, content);
            if (i % 3 == 0) {
                const std::string alias = uniquePath("hl_");
                vfs.addHardlink(path, alias);
            }
            if (i % 7 == 0) {
                vfs.addSymlink(uniquePath("sym_"), "d" +
                                                   std::to_string(i % 5) +
                                                   "/f_" +
                                                   std::to_string(i));
            }
        }

        Snapshot snap_old = scanTree(vfs, "root").snapshot;
        OModel oracle_old = walkOracle(vfs);

        for (int step = 0; step < 25; ++step) {
            const OModel before = walkOracle(vfs);
            std::vector<std::string> regular_paths;
            std::vector<std::string> symlink_paths;
            for (const auto& [path, entry] : before.entries) {
                if (entry.kind == EntryKind::Regular) regular_paths.push_back(path);
                if (entry.kind == EntryKind::Symlink) symlink_paths.push_back(path);
            }
            if (regular_paths.empty()) {
                vfs.addFile(uniquePath("f_"), "late-" + std::to_string(step));
            }

            const int op = static_cast<int>(rng() % 9U);
            switch (op) {
            case 0: { // add a fresh file
                vfs.addFile(uniquePath("new_"),
                            "mut-" + std::to_string(step) + "-" +
                                std::to_string(rng() % 1000U));
                break;
            }
            case 1: { // add a hardlink to an existing regular file
                const std::string& source =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.addHardlink(source, uniquePath("link_"));
                break;
            }
            case 2: { // delete a path (cross link removal)
                const std::string& victim =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.removePath(victim);
                break;
            }
            case 3: { // rename / move a regular path
                const std::string& source =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.renamePath(source, uniquePath("mv_"));
                break;
            }
            case 4: { // modify content
                const std::string& target =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.modifyContent(target,
                                  "changed-" + std::to_string(step) + "-" +
                                      std::to_string(rng() % 100000U),
                                  1700000000LL + step);
                break;
            }
            case 5: { // chmod
                const std::string& target =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.chmodPath(target, (rng() % 2U == 0U) ? 0600U : 0644U);
                break;
            }
            case 6: { // chown
                const std::string& target =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.chownPath(target, 1000U + static_cast<std::uint32_t>(rng() % 3U),
                              1000U);
                break;
            }
            case 7: { // add or retarget a symlink
                if (!symlink_paths.empty() && (rng() % 2U == 0U)) {
                    const std::string& target =
                        symlink_paths[static_cast<std::size_t>(rng() % symlink_paths.size())];
                    vfs.replaceSymlinkTarget(target,
                                             "target-" + std::to_string(step));
                } else {
                    vfs.addSymlink(uniquePath("sym_"),
                                   "some/target/" + std::to_string(step));
                }
                break;
            }
            default: { // touch mtime only
                const std::string& target =
                    regular_paths[static_cast<std::size_t>(rng() % regular_paths.size())];
                vfs.touchMtime(target, 1700001000LL + step,
                               static_cast<std::uint32_t>(rng() % 1000000U));
                break;
            }
            }

            Snapshot snap_new = scanTree(vfs, "root").snapshot;
            OModel oracle_new = walkOracle(vfs);
            ChangeSet actual = diffSnapshots(snap_old, snap_new);
            OExpected expected = oracleDiff(oracle_old, oracle_new);
            assertChangeMatchesOracle(actual, expected);

            snap_old = std::move(snap_new);
            oracle_old = std::move(oracle_new);
        }
    }
}
