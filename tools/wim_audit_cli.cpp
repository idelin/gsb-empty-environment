// Command-line front-end for the wim_audit static library.
//
// Usage: wim_audit [--json] [--max-ratio N] [--max-uncompressed BYTES]
//                  [--max-chunk-size BYTES] [--help] <image.wim>
//
// Exit codes: 0 = image passed the audit (no error findings);
//              1 = image is malicious/malformed (or unreadable);
//              2 = invalid command-line usage.

#include "wim_audit/wim_audit.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::uint64_t parse_size(const std::string& text, bool* ok) {
    *ok = true;
    if (text.empty()) {
        *ok = false;
        return 0;
    }
    char* end = nullptr;
    unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    std::uint64_t multiplier = 1;
    if (end != text.c_str()) {
        char suffix = static_cast<char>(std::toupper(static_cast<unsigned char>(*end)));
        if (end[1] != '\0') {
            *ok = false;
            return 0;
        }
        switch (suffix) {
            case 'K': multiplier = 1024ULL; break;
            case 'M': multiplier = 1024ULL * 1024ULL; break;
            case 'G': multiplier = 1024ULL * 1024ULL * 1024ULL; break;
            default: *ok = false; return 0;
        }
    }
    return static_cast<std::uint64_t>(value) * multiplier;
}

void print_help(const char* argv0) {
    std::printf(
        "wim_audit - pre-parse security auditor for untrusted MSWIM images\n"
        "\n"
        "Usage: %s [options] <image.wim>\n"
        "\n"
        "Options:\n"
        "  --json                     emit machine-readable JSON report\n"
        "  --max-ratio N              max declared/stored expansion ratio (default 100000)\n"
        "  --max-uncompressed BYTES   max single-resource uncompressed size (K/M/G suffix)\n"
        "  --max-chunk-size BYTES     max dwCompressionSize sanity ceiling\n"
        "  --no-overlaps              disable physical overlap analysis\n"
        "  --no-chunks                disable chunk table analysis\n"
        "  --no-directories           disable DIRENTRY necklace walk\n"
        "  -h, --help                 show this help\n"
        "\n"
        "Exit status: 0 = safe, 1 = violations detected/unreadable, 2 = usage error.\n",
        argv0);
}

}  // namespace

int main(int argc, char** argv) {
    bool as_json = false;
    std::string path;
    wim_audit::AuditOptions options;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need_value = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: option %s requires a value\n", name);
                std::exit(2);
            }
            return std::string(argv[++i]);
        };

        if (arg == "-h" || arg == "--help") {
            print_help(argv[0]);
            return 0;
        } else if (arg == "--json") {
            as_json = true;
        } else if (arg == "--max-ratio") {
            bool ok = false;
            std::uint64_t value = parse_size(need_value("--max-ratio"), &ok);
            if (!ok) {
                std::fprintf(stderr, "error: invalid --max-ratio value\n");
                return 2;
            }
            options.max_expansion_ratio = value;
        } else if (arg == "--max-uncompressed") {
            bool ok = false;
            std::uint64_t value = parse_size(need_value("--max-uncompressed"), &ok);
            if (!ok) {
                std::fprintf(stderr, "error: invalid --max-uncompressed value\n");
                return 2;
            }
            options.max_uncompressed_bytes = value;
        } else if (arg == "--max-chunk-size") {
            bool ok = false;
            std::uint64_t value = parse_size(need_value("--max-chunk-size"), &ok);
            if (!ok || value > UINT32_MAX) {
                std::fprintf(stderr, "error: invalid --max-chunk-size value\n");
                return 2;
            }
            options.max_chunk_size = static_cast<std::uint32_t>(value);
        } else if (arg == "--no-overlaps") {
            options.check_overlaps = false;
        } else if (arg == "--no-chunks") {
            options.check_chunks = false;
        } else if (arg == "--no-directories") {
            options.check_directories = false;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s' (see --help)\n", arg.c_str());
            return 2;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::fprintf(stderr, "error: unexpected extra argument '%s'\n", arg.c_str());
            return 2;
        }
    }

    if (path.empty()) {
        std::fprintf(stderr, "error: no image path given\n\n");
        print_help(argv[0]);
        return 2;
    }

    wim_audit::AuditReport report = wim_audit::audit_file(path, options);
    if (as_json) {
        std::fputs(report.to_json().c_str(), stdout);
    } else {
        std::fputs(report.to_text().c_str(), stdout);
    }
    return report.valid ? 0 : 1;
}
