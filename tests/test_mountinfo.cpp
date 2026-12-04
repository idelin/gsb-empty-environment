#include "test_framework.hpp"

#include "snapshot_scan/mountinfo.hpp"

#include <string>

using namespace ss;

SS_TEST(mountinfo_parses_realistic_lines_and_escapes) {
    const std::string content =
        "495 258 0:99 / / rw,nosuid,nodev,relatime - tmpfs tmpfs rw,mode=755,uid=1000\n"
        "100 495 8:1 /data /srv/data rw,relatime - ext4 /dev/sda1 rw\n"
        "101 495 0:100 /proc /proc rw,nosuid,nodev,noexec - proc proc rw\n"
        "102 495 0:5 /null /dev/null rw - devtmpfs devtmpfs rw\n"
        "103 495 0:20 /a\\040b /mnt/with\\040space rw - tmpfs tmpfs rw\n";

    auto boundary = ProcMountBoundary::parse(content);
    SS_CHECK_TRUE(boundary.has_value());
    if (!boundary.has_value()) return;
    const auto& mounts = boundary->mounts();
    SS_CHECK_EQ(mounts.size(), 5U);

    SS_CHECK_EQ(mounts[1].mount_point, std::string("/srv/data"));
    SS_CHECK_EQ(mounts[1].fstype, std::string("ext4"));
    SS_CHECK_EQ(mounts[1].source, std::string("/dev/sda1"));
    SS_CHECK_EQ(mounts[1].major, 8U);
    SS_CHECK_EQ(mounts[1].minor, 1U);
    SS_CHECK_EQ(mounts[4].mount_point, std::string("/mnt/with space"));

    SS_CHECK_TRUE(boundary->isMountBoundary("/srv", "data"));
    SS_CHECK_TRUE(boundary->isMountBoundary("", "/proc"));
    SS_CHECK_TRUE(boundary->isMountBoundary("", "mnt/with space"));
    SS_CHECK_FALSE(boundary->isMountBoundary("/root", "mnt/other"));
    SS_CHECK_FALSE(boundary->isMountBoundary("/srv", "data/subdir"));
}

SS_TEST(mountinfo_handles_empty_and_garbage) {
    SS_CHECK_TRUE(ProcMountBoundary::parse("").has_value());
    auto parsed = ProcMountBoundary::parse("garbage line\ntoo few fields\n");
    SS_CHECK_TRUE(parsed.has_value());
    if (parsed.has_value()) {
        SS_CHECK_EQ(parsed->mounts().size(), 0U);
        SS_CHECK_FALSE(parsed->isMountBoundary("/", "anything"));
    }
}

SS_TEST(mountinfo_loads_from_proc_self_without_crash) {
    ProcMountBoundary loaded = ProcMountBoundary::loadFromProcSelf();
    // In the build container /proc/self/mountinfo is normally readable; the
    // call must never throw and must answer deterministically.
    (void)loaded.isMountBoundary("/", "nonexistent-boundary-path-xyz");
    SS_CHECK_TRUE(true);
}
