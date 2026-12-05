// Command line front-end for the udif_guard static auditor.
//
// Usage: dmg_audit [options] <image.dmg> [image2.dmg ...]
// Exit code: 0 when every image passes (no Error findings),
//            1 when at least one image is malicious/unreadable,
//            2 for usage errors.

#include "udif_guard/udif_guard.hpp"

#include "../src/codec.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

void print_usage(const char* program) {
    std::cout
        << "udif_guard dmg_audit - static UDIF/DMG structural auditor\n\n"
        << "Usage: " << program << " [options] <image.dmg> [more...]\n\n"
        << "Options:\n"
        << "  --json                     Emit JSON reports\n"
        << "  --block-ratio <number>     Per-chunk expansion budget "
           "(default 1024)\n"
        << "  --total-ratio <number>     Aggregate expansion budget "
           "(default 1024)\n"
        << "  --max-expanded <bytes>     Absolute expanded-byte cap "
           "(default 0=off)\n"
        << "  --sector-count <sectors>   Force koly.SectorCount bound\n"
        << "  --no-strict-unknown        Downgrade unknown chunk types to "
           "warnings\n"
        << "  -h, --help                 Show this help\n";
}

}  // namespace

int main(int argc, char** argv) {
    udif_guard::AuditOptions options;
    bool as_json = false;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto require_value = [&](const char* option) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "dmg_audit: option " << option
                          << " requires a value\n";
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--json") {
            as_json = true;
        } else if (arg == "--block-ratio") {
            const char* value = require_value("--block-ratio");
            if (value == nullptr) return 2;
            options.max_block_expansion_ratio = std::stod(value);
        } else if (arg == "--total-ratio") {
            const char* value = require_value("--total-ratio");
            if (value == nullptr) return 2;
            options.max_total_expansion_ratio = std::stod(value);
        } else if (arg == "--max-expanded") {
            const char* value = require_value("--max-expanded");
            if (value == nullptr) return 2;
            options.max_total_expanded_bytes =
                static_cast<std::uint64_t>(std::stoull(value));
        } else if (arg == "--sector-count") {
            const char* value = require_value("--sector-count");
            if (value == nullptr) return 2;
            options.sector_count_override =
                static_cast<std::uint64_t>(std::stoull(value));
        } else if (arg == "--no-strict-unknown") {
            options.strict_unknown_types = false;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "dmg_audit: unknown option: " << arg << "\n\n";
            print_usage(argv[0]);
            return 2;
        } else {
            paths.push_back(arg);
        }
    }

    if (paths.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    int exit_code = 0;
    if (as_json) std::cout << "[\n";
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const std::string& path = paths[i];
        udif_guard::AuditReport report = udif_guard::audit_file(path, options);
        if (!report.safe) exit_code = 1;

        if (as_json) {
            if (i != 0) std::cout << ",\n";
            std::cout << "  {\"file\": \""
                      << udif_guard::codec::json_escape(path)
                      << "\", \"report\": " << udif_guard::report_to_json(report)
                      << "  }";
        } else {
            if (paths.size() > 1) {
                std::cout << "===== " << path << " =====\n";
            }
            std::cout << udif_guard::report_to_text(report);
        }
    }
    if (as_json) std::cout << "\n]\n";
    return exit_code;
}
