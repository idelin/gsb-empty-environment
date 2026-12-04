#pragma once

#include "snapshot_scan/paths.hpp"
#include "snapshot_scan/types.hpp"

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ss {

// Extra boundary policy evaluated in addition to the st_dev rule. This catches
// mount points that share the root superblock (notably same-device bind
// mounts), which st_dev alone cannot reveal.
//
// `root_abs` is the root path as handed to the VFS (may be empty for an
// in-memory VFS); `logical_rel` is the root-relative POSIX path of the
// candidate directory ("" for the root itself).
class IMountBoundaryPolicy {
public:
    virtual ~IMountBoundaryPolicy() = default;

    virtual bool isMountBoundary(std::string_view root_abs,
                                  std::string_view logical_rel) const = 0;
};

// Policy driven by an explicit set of root-relative mount paths, used by the
// simulated VFS and by tests.
class InMemoryMountBoundary final : public IMountBoundaryPolicy {
public:
    explicit InMemoryMountBoundary(std::vector<std::string> logical_paths) {
        for (std::string& path : logical_paths) {
            std::string normalized;
            if (normalizeLogicalPath(path, normalized)) {
                paths_.insert(normalized);
            } else {
                paths_.insert(path);
            }
        }
    }

    bool isMountBoundary(std::string_view /*root_abs*/,
                        std::string_view logical_rel) const override {
        std::string normalized;
        if (!normalizeLogicalPath(logical_rel, normalized)) {
            return false;
        }
        return paths_.find(normalized) != paths_.end();
    }

    const std::unordered_set<std::string>& paths() const noexcept { return paths_; }

private:
    std::unordered_set<std::string> paths_;
};

} // namespace ss
