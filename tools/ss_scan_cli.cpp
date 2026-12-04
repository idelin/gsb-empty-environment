#include "snapshot_scan/mountinfo.hpp"
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void printUsage(const char* program) {
    std::printf(
        "Usage: %s <root-path> [options]\n"
        "  --no-hash           Do not compute SHA-256 content references\n"
        "  --max-depth <n>     Maximum directory depth (default 256)\n"
        "  --mountinfo         Also isolate Linux mount points from /proc/self/mountinfo\n"
        "  --show-audit        Print every audit event\n"
        "  --show-links        Print hardlink classes and link references\n"
        "  -h, --help          Show this help\n",
        program);
}

std::uint32_t parseUInt(const std::string& text) {
    return static_cast<std::uint32_t>(std::stoul(text));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    std::string root;
    ss::ScanConfig config;
    bool show_audit = false;
    bool show_links = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--no-hash") {
            config.hash_regular_files = false;
        } else if (arg == "--mountinfo") {
            config.mount_policy =
                std::make_shared<ss::ProcMountBoundary>(
                    ss::ProcMountBoundary::loadFromProcSelf());
        } else if (arg == "--show-audit") {
            show_audit = true;
        } else if (arg == "--show-links") {
            show_links = true;
        } else if (arg == "--max-depth") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: --max-depth requires a value\n");
                return 2;
            }
            config.max_depth = parseUInt(argv[++i]);
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option: %s\n", arg.c_str());
            printUsage(argv[0]);
            return 2;
        } else if (root.empty()) {
            root = arg;
        } else {
            std::fprintf(stderr, "error: unexpected positional argument: %s\n",
                         arg.c_str());
            return 2;
        }
    }

    if (root.empty()) {
        std::fprintf(stderr, "error: missing root path\n");
        printUsage(argv[0]);
        return 2;
    }

    ss::PosixVfs vfs;
    ss::ScanResult result = ss::scanTree(vfs, root, config);
    const ss::Snapshot& snapshot = result.snapshot;

    std::printf("%s", ss::formatReport(snapshot).c_str());

    if (show_links) {
        std::printf("\nHardlink classes (%zu):\n", snapshot.classes.size());
        for (const ss::HardlinkClass& cls : snapshot.classes) {
            if (cls.observed_link_count <= 1U) {
                continue;
            }
            std::printf("  %s kind=%s nlink=%u observed=%u primary=%s\n",
                        cls.id.c_str(), ss::toString(cls.kind), cls.stat_nlink,
                        cls.observed_link_count, cls.primary_path.c_str());
            for (const std::string& path : cls.paths) {
                const bool is_primary = (path == cls.primary_path);
                std::printf("    %s %s\n", is_primary ? "P" : "L",
                            path.c_str());
                if (is_primary && !cls.digest_hex.empty()) {
                    std::printf("      sha256=%s size=%llu\n",
                                cls.digest_hex.c_str(),
                                static_cast<unsigned long long>(cls.size));
                }
            }
        }
    }

    if (show_audit) {
        std::printf("\nAudit events (%zu):\n", snapshot.audit.size());
        for (const ss::AuditEvent& event : snapshot.audit) {
            std::string errno_suffix;
            if (event.errno_value != 0) {
                errno_suffix = " errno=" + std::to_string(event.errno_value);
            }
            std::printf("  #%llu [%s] %s%s",
                        static_cast<unsigned long long>(event.seq),
                        ss::toString(event.code),
                        event.path.empty() ? "<root>" : event.path.c_str(),
                        errno_suffix.c_str());
            if (!event.detail.empty()) {
                std::printf(" -- %s", event.detail.c_str());
            }
            std::printf("\n");
        }
    }

    return result.status == ss::ScanStatus::Ok ? 0 : 1;
}
