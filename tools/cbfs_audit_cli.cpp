// Command-line front-end for the cbfs_audit static library.
// Exit codes: 0 = image accepted (no blocking findings),
//              1 = image rejected (malicious/malformed CBFS),
//              2 = usage or file I/O error.

#include "cbfs_audit/cbfs_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void printUsage(const char* program) {
    std::printf(
        "Usage: %s <image.cbfs> [options]\n"
        "Static CBFS security auditor (pure C++17, no dependencies).\n\n"
        "Options:\n"
        "  --base <offset>          CBFS region base offset inside the image (default 0)\n"
        "  --region-size <bytes>    CBFS region size (default: to end of image)\n"
        "  -H, --header-offset <o>  Master header offset relative to region base;\n"
        "                           skips automatic discovery\n"
        "  --pointer                Only use the trailing header pointer\n"
        "  --scan                   Only use magic scanning\n"
        "  --max-ratio <n>          Max decompressed/physical expansion ratio (default 100)\n"
        "  --max-decomp <bytes>     Absolute declared decompressed-size cap (default 0=off)\n"
        "  -h, --help               Show this help\n",
        program);
}

bool parseU64(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 0);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    cbfs_audit::AuditOptions options;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto requireValue = [&](std::string& out) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: option %s requires a value\n", arg.c_str());
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--base") {
            std::string value;
            if (!requireValue(value)) return 2;
            if (!parseU64(value, options.region_base)) {
                std::fprintf(stderr, "error: invalid --base value '%s'\n", value.c_str());
                return 2;
            }
        } else if (arg == "--region-size") {
            std::string value;
            if (!requireValue(value)) return 2;
            if (!parseU64(value, options.region_size)) {
                std::fprintf(stderr, "error: invalid --region-size value '%s'\n",
                             value.c_str());
                return 2;
            }
        } else if (arg == "-H" || arg == "--header-offset") {
            std::string value;
            if (!requireValue(value)) return 2;
            std::uint64_t parsed = 0;
            if (!parseU64(value, parsed)) {
                std::fprintf(stderr, "error: invalid header offset '%s'\n", value.c_str());
                return 2;
            }
            options.header_offset = static_cast<std::int64_t>(parsed);
        } else if (arg == "--pointer") {
            options.discovery = cbfs_audit::AuditOptions::Discovery::TrailingPointer;
        } else if (arg == "--scan") {
            options.discovery = cbfs_audit::AuditOptions::Discovery::MagicScan;
        } else if (arg == "--max-ratio") {
            std::string value;
            if (!requireValue(value)) return 2;
            if (!parseU64(value, options.max_expansion_ratio)) {
                std::fprintf(stderr, "error: invalid --max-ratio value '%s'\n",
                             value.c_str());
                return 2;
            }
        } else if (arg == "--max-decomp") {
            std::string value;
            if (!requireValue(value)) return 2;
            if (!parseU64(value, options.max_decompressed_size)) {
                std::fprintf(stderr, "error: invalid --max-decomp value '%s'\n",
                             value.c_str());
                return 2;
            }
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s'\n", arg.c_str());
            printUsage(argv[0]);
            return 2;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::fprintf(stderr, "error: unexpected extra argument '%s'\n", arg.c_str());
            return 2;
        }
    }

    if (path.empty()) {
        std::fprintf(stderr, "error: no image path given\n");
        printUsage(argv[0]);
        return 2;
    }

    cbfs_audit::AuditResult result = cbfs_audit::auditFile(path, options);
    std::printf("%s", result.report().c_str());

    for (const cbfs_audit::Finding& finding : result.findings) {
        if (finding.code == cbfs_audit::FindingCode::IoError) {
            return 2;
        }
    }
    return result.accepted ? 0 : 1;
}
