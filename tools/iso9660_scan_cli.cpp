// Command-line front-end for the iso9660_scan static library.
//
// Usage: iso9660-scan <image.iso> [--json] [--help] [--version]
// Exit codes:
//   0  scan completed with no HIGH/CRITICAL findings
//   1  scan completed and found at least one HIGH/CRITICAL issue
//   2  usage or file I/O error

#include "iso9660scan/iso9660_scan.hpp"

#include <cstdio>
#include <cstring>
#include <string>

using namespace iso9660scan;

namespace {

void print_usage(const char* program) {
    std::printf(
        "Usage: %s <image.iso> [--json]\n"
        "  Scan a raw ISO 9660 / Rock Ridge image buffer for parsing attack surfaces.\n"
        "  --json   emit machine-readable JSON instead of the text report\n"
        "  --version print library version\n"
        "  --help    show this help\n"
        "Exit code 1 means HIGH/CRITICAL findings were reported.\n",
        program);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 2;
    }

    std::string path;
    bool as_json = false;
    for (int i = 1; i < argc; ++i) {
        const char* argument = argv[i];
        if (std::strcmp(argument, "--help") == 0 || std::strcmp(argument, "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (std::strcmp(argument, "--version") == 0) {
            std::printf("iso9660-scan %s\n", kLibraryVersion);
            return 0;
        }
        if (std::strcmp(argument, "--json") == 0) {
            as_json = true;
            continue;
        }
        if (argument[0] == '-' && argument[1] != '\0') {
            std::fprintf(stderr, "Unknown option: %s\n", argument);
            print_usage(argv[0]);
            return 2;
        }
        if (!path.empty()) {
            std::fprintf(stderr, "Unexpected extra argument: %s\n", argument);
            return 2;
        }
        path = argument;
    }

    if (path.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    ScanResult result = scan_file(path);
    if (!result.scanned) {
        std::fprintf(stderr, "error: cannot scan %s\n", path.c_str());
        for (const Finding& finding : result.findings) {
            std::fprintf(stderr, "  %s: %s\n", finding.rule.c_str(),
                         finding.title.c_str());
        }
        return 2;
    }

    if (as_json) {
        std::printf("%s", result.to_json().c_str());
    } else {
        std::printf("%s", result.report_text().c_str());
    }

    return result.has_severity_at_least(Severity::High) ? 1 : 0;
}
