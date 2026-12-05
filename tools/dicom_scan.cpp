#include "dicom_guard/dicom_guard.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(const char* program) {
    std::cout << "Usage: " << program << " [options] <dicom-file> [dicom-file...]\n"
                 "  --max-depth <n>   Maximum sequence nesting depth (default 64)\n"
                 "  --max-items <n>   Maximum total Item count (default 200000)\n"
                 "  --no-order         Disable tag monotonic ordering checks\n"
                 "  --no-bot           Disable Basic Offset Table validation\n"
                 "  -h, --help         Show this help\n"
                 "\nExit code: 0 = accepted (no High/Critical findings),\n"
                 "           1 = blocked or scan error, 2 = invalid arguments.\n";
}

}  // namespace

int main(int argc, char** argv) {
    dicom_guard::Options options;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            printUsage(argv[0]);
            return 0;
        }
        if (argument == "--max-depth") {
            if (++i >= argc) {
                std::cerr << "error: --max-depth requires a value\n";
                return 2;
            }
            options.maxNestingDepth = static_cast<std::size_t>(std::strtoull(argv[i], nullptr, 10));
        } else if (argument == "--max-items") {
            if (++i >= argc) {
                std::cerr << "error: --max-items requires a value\n";
                return 2;
            }
            options.maxItems = static_cast<std::size_t>(std::strtoull(argv[i], nullptr, 10));
        } else if (argument == "--no-order") {
            options.checkTagOrder = false;
        } else if (argument == "--no-bot") {
            options.checkBot = false;
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "error: unknown option " << argument << "\n";
            printUsage(argv[0]);
            return 2;
        } else {
            files.push_back(argument);
        }
    }

    if (files.empty()) {
        printUsage(argv[0]);
        return 2;
    }

    int exitCode = 0;
    for (const std::string& path : files) {
        const dicom_guard::ScanResult result = dicom_guard::scanFile(path, options);
        std::cout << "======================================================================\n";
        std::cout << "File: " << path << "\n";
        std::cout << result.report();
        if (result.blocked || !result.completed) {
            exitCode = 1;
        }
    }
    return exitCode;
}
