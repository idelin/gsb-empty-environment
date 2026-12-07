#include "ecoff_scan/ecoff_scanner.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_usage(const char *program) {
    std::cout << "Usage: " << program << " [options] <ecoff-image> [more-images...]\n"
                 "Options:\n"
                 "  --max-input=<bytes>   Maximum image size to scan (default 268435456)\n"
                 "  --no-overlaps         Disable interval-overlap detection\n"
                 "  --no-graph            Disable symbol/auxiliary cycle analysis\n"
                 "  --reject-warnings     Treat warnings as rejection\n"
                 "  -h, --help            Show this help\n";
}

std::uint64_t parse_number(const std::string &text) {
    return static_cast<std::uint64_t>(std::strtoull(text.c_str(), nullptr, 10));
}

} // namespace

int main(int argc, char **argv) {
    ecoff_scan::ScanOptions options;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            print_usage(argv[0]);
            return 0;
        } else if (argument == "--no-overlaps") {
            options.detect_interval_overlaps = false;
        } else if (argument == "--no-graph") {
            options.analyze_reference_graph = false;
        } else if (argument == "--reject-warnings") {
            options.reject_on_warnings = true;
        } else if (argument.rfind("--max-input=", 0) == 0) {
            options.max_input_bytes = parse_number(argument.substr(12));
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "Unknown option: " << argument << '\n';
            print_usage(argv[0]);
            return 2;
        } else {
            paths.push_back(argument);
        }
    }

    if (paths.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    int exit_code = 0;
    for (const std::string &path : paths) {
        const ecoff_scan::ScanReport report = ecoff_scan::scan_ecoff_file(path, options);
        std::cout << "=== " << path << " ===\n";
        std::cout << ecoff_scan::format_scan_report(report);
        if (report.verdict == ecoff_scan::Verdict::Rejected) {
            exit_code = 1;
        }
    }
    return exit_code;
}
