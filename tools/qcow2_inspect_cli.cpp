// qcow2-inspect: command line front-end for the QCOW2 security inspector.
// Usage: qcow2-inspect [--allow-any-backing] [--help] <image.qcow2> [<image>...]

#include "qcow2_inspector.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& out) {
    out << "Usage: qcow2-inspect [--allow-any-backing] <image.qcow2> [<image.qcow2>...]\n"
           "  --allow-any-backing  only block backing files with dangerous patterns\n"
           "                       (default policy blocks every non-empty backing_file)\n"
           "  --help               show this help\n"
           "Exit codes: 0 = accepted, 1 = security findings blocked, 2 = I/O or usage error\n";
}

}  // namespace

int main(int argc, char** argv) {
    qcow2::Qcow2Policy policy;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            printUsage(std::cout);
            return 0;
        }
        if (arg == "--allow-any-backing") {
            policy.block_all_backing_files = false;
            continue;
        }
        if (arg.rfind("--", 0) == 0) {
            std::cerr << "qcow2-inspect: unknown option " << arg << "\n";
            printUsage(std::cerr);
            return 2;
        }
        paths.push_back(arg);
    }

    if (paths.empty()) {
        printUsage(std::cerr);
        return 2;
    }

    qcow2::Qcow2Inspector inspector(policy);
    int worst_exit = 0;

    for (const std::string& path : paths) {
        std::cout << "=== " << path << " ===\n";
        qcow2::Qcow2Report report = inspector.inspectFile(path);
        std::cout << report.summarize();
        const int code = report.exitCode();
        if (code > worst_exit) {
            worst_exit = code;
        }
        if (!report.accepted()) {
            std::cout << "VERDICT: BLOCKED\n\n";
        } else {
            std::cout << "VERDICT: ACCEPTED\n\n";
        }
    }

    return worst_exit;
}
