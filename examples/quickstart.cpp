// Minimal embeddable usage sketch: build a simulated tree with hardlinks, a
// foreign-device mount and a symlink loop, scan twice around mutations and
// classify the incremental changes. The same calls work with PosixVfs on a
// real filesystem root.
#include "snapshot_scan/diff.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/sim_vfs.hpp"

#include <cstdio>

using namespace ss;

int main() {
    SimVfs vfs;
    vfs.addFile("docs/report.txt", "quarterly report v1");
    vfs.addHardlink("docs/report.txt", "archive/report-link.txt");
    vfs.addMount("proc", kSimProcDev);
    vfs.addFile("proc/version", "Linux proc", SimFileOptions{}, kSimProcDev);
    vfs.addSymlink("docs/self-loop", "docs/self-loop");

    const Snapshot first = scanTree(vfs, "demo-root").snapshot;

    vfs.modifyContent("docs/report.txt", "quarterly report v2");
    vfs.removePath("archive/report-link.txt");
    vfs.addFile("docs/new.txt", "brand new document");

    const Snapshot second = scanTree(vfs, "demo-root").snapshot;
    const ChangeSet changes = diffSnapshots(first, second);

    std::printf("%s\n", changes.summary().c_str());
    for (const PathChange& change : changes.path_changes) {
        std::printf("  %-20s %s\n", toString(change.kind), change.path.c_str());
    }
    for (const HardlinkChange& change : changes.hardlink_changes) {
        std::printf("  hardlink %-28s %-18s primary '%s' -> '%s'\n",
                    change.class_id.c_str(), toString(change.kind),
                    change.old_primary.c_str(), change.new_primary.c_str());
    }
    std::printf("second scan: entries=%llu boundary_skips=%llu "
                "race_rejections=%llu audit=%llu\n",
                static_cast<unsigned long long>(second.report.entry_count),
                static_cast<unsigned long long>(second.report.boundary_skip_count),
                static_cast<unsigned long long>(second.report.race_rejection_count),
                static_cast<unsigned long long>(second.report.audit_count));
    return 0;
}
