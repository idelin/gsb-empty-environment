// btrfs-approve: command-line mount approver built on libbtrfsguard.
//
// Usage: btrfs-approve [--json] <image> [<image> ...]
// Exit status: 0 = every image accepted; 1 = at least one image rejected;
//              2 = usage or I/O error.

#include "btrfs_guard/btrfs_guard.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& output, const char* program) {
    output << "Usage: " << program << " [--json] <btrfs-image> [<btrfs-image>...]\n"
           << "Verifies untrusted Btrfs raw images before kernel mount.\n"
           << "Exit codes: 0 accepted, 1 rejected, 2 usage/IO error.\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json_output = false;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "-h" || argument == "--help") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "btrfs-approve: unknown option: " << argument << '\n';
            printUsage(std::cerr, argv[0]);
            return 2;
        } else {
            paths.push_back(argument);
        }
    }

    if (paths.empty()) {
        printUsage(std::cerr, argv[0]);
        return 2;
    }

    int exit_code = 0;
    for (const std::string& path : paths) {
        try {
            const btrfs_guard::Report report =
                btrfs_guard::verifyFile(path);
            if (json_output) {
                std::cout << report.renderJson(path) << '\n';
            } else {
                std::cout << report.renderText(path);
            }
            if (!report.accepted) {
                exit_code = 1;
            }
        } catch (const std::exception& error) {
            std::cerr << "btrfs-approve: " << error.what() << '\n';
            exit_code = 2;
        }
    }

    return exit_code;
}
