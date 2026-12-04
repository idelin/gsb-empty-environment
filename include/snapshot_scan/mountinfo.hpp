#pragma once

#include "snapshot_scan/mount_policy.hpp"

#include <optional>
#include <string>
#include <vector>

namespace ss {

struct MountInfoEntry {
    std::string mount_point;
    std::string fstype;
    std::string source;
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
};

// IMountBoundaryPolicy backed by Linux /proc/self/mountinfo. It catches mount
// points (including same-device bind mounts) that the st_dev rule cannot.
class ProcMountBoundary final : public IMountBoundaryPolicy {
public:
    static std::optional<ProcMountBoundary> parse(std::string_view content);

    // Read /proc/self/mountinfo. Returns an empty policy (no boundaries) when
    // the file is unavailable (e.g. non-Linux or restricted sandbox).
    static ProcMountBoundary loadFromProcSelf();

    explicit ProcMountBoundary(std::vector<MountInfoEntry> mounts)
        : mounts_(std::move(mounts)) {}

    bool isMountBoundary(std::string_view root_abs,
                         std::string_view logical_rel) const override;

    const std::vector<MountInfoEntry>& mounts() const noexcept { return mounts_; }

private:
    std::vector<MountInfoEntry> mounts_;
};

} // namespace ss
