#include "snapshot_scan/hardlinks.hpp"

#include <algorithm>
#include <map>

namespace ss {

std::string electPrimaryPath(const std::vector<std::string>& paths) {
    if (paths.empty()) {
        return {};
    }
    // Bytewise lexicographic minimum is a total, stable, locale-independent
    // election rule. Paths are unique within a snapshot, so no tie-break is
    // required.
    return *std::min_element(paths.begin(), paths.end());
}

std::vector<HardlinkClass> buildHardlinkClasses(std::vector<FileEntry>& entries) {
    std::sort(entries.begin(), entries.end(),
              [](const FileEntry& lhs, const FileEntry& rhs) {
                  return lhs.path < rhs.path;
              });

    std::map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const FileEntry& entry = entries[index];
        const std::string id = makeClassId(entry.stat.dev, entry.stat.ino);
        groups[id].push_back(index);
    }

    std::vector<HardlinkClass> classes;
    classes.reserve(groups.size());

    for (const auto& [class_id, indices] : groups) {
        HardlinkClass cls;
        cls.id = class_id;
        cls.observed_link_count = static_cast<std::uint32_t>(indices.size());

        std::vector<std::string> paths;
        paths.reserve(indices.size());
        for (std::size_t index : indices) {
            paths.push_back(entries[index].path);
        }
        std::sort(paths.begin(), paths.end());
        cls.paths = paths;
        cls.primary_path = electPrimaryPath(cls.paths);

        const FileEntry* primary = nullptr;
        for (std::size_t index : indices) {
            FileEntry& entry = entries[index];
            entry.class_id = class_id;
            entry.primary_path = cls.primary_path;
            entry.observed_link_count = cls.observed_link_count;
            entry.is_primary = (entry.path == cls.primary_path);
            if (entry.path == cls.primary_path) {
                primary = &entry;
            }
        }

        if (primary != nullptr) {
            cls.dev = primary->stat.dev;
            cls.ino = primary->stat.ino;
            cls.kind = primary->kind;
            cls.stat_nlink = primary->stat.nlink;
            cls.digest_hex = primary->digest_hex;
            cls.size = primary->stat.size;
            cls.primary_stat = primary->stat;
            cls.nlink_matches_observed =
                (cls.stat_nlink == cls.observed_link_count);
        }
        classes.push_back(std::move(cls));
    }

    std::sort(classes.begin(), classes.end(),
              [](const HardlinkClass& lhs, const HardlinkClass& rhs) {
                  if (lhs.dev != rhs.dev) {
                      return lhs.dev < rhs.dev;
                  }
                  return lhs.ino < rhs.ino;
              });
    return classes;
}

} // namespace ss
