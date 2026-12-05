// Command-line wrapper around the vmdk_audit library.
//
// Usage:
//   vmdk_audit_cli <image.vmdk> [--json] [--max-chain-depth N]
//
// Exit codes: 0 = admit, 2 = review (warnings only), 3 = reject (critical),
//              1 = usage / I/O error.

#include "vmdk_audit/vmdk_audit.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(const char* program) {
    std::cerr << "Usage: " << program
              << " <image.vmdk> [--json] [--max-chain-depth N]\n";
}

bool readFileAll(const std::string& path, std::vector<uint8_t>& output) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        std::cerr << "error: cannot open " << path << " for reading\n";
        return false;
    }
    const std::streamsize size = input.tellg();
    if (size < 0) {
        std::cerr << "error: cannot determine size of " << path << "\n";
        return false;
    }
    input.seekg(0, std::ios::beg);
    output.resize(static_cast<std::size_t>(size));
    if (size > 0 &&
        !input.read(reinterpret_cast<char*>(output.data()), size)) {
        std::cerr << "error: short read on " << path << "\n";
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string path;
    bool jsonOutput = false;
    uint32_t maxChainDepth = 32;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            jsonOutput = true;
        } else if (argument == "--max-chain-depth") {
            if (i + 1 >= argc) {
                printUsage(argv[0]);
                return 1;
            }
            maxChainDepth = static_cast<uint32_t>(
                std::stoul(argv[++i]));
        } else if (argument == "--help" || argument == "-h") {
            printUsage(argv[0]);
            return 0;
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "error: unknown option " << argument << "\n";
            printUsage(argv[0]);
            return 1;
        } else if (path.empty()) {
            path = argument;
        } else {
            std::cerr << "error: unexpected extra argument " << argument << "\n";
            printUsage(argv[0]);
            return 1;
        }
    }

    if (path.empty()) {
        printUsage(argv[0]);
        return 1;
    }

    std::vector<uint8_t> image;
    if (!readFileAll(path, image)) {
        return 1;
    }

    vmdk_audit::AuditOptions options;
    options.maxChainDepth = maxChainDepth;
    const vmdk_audit::AuditReport report =
        vmdk_audit::auditBuffer(image, options);

    if (jsonOutput) {
        std::cout << report.toJson();
    } else {
        std::cout << report.toText();
    }

    switch (report.verdict) {
        case vmdk_audit::Verdict::Admit:
            return 0;
        case vmdk_audit::Verdict::Review:
            return 2;
        case vmdk_audit::Verdict::Reject:
            return 3;
    }
    return 1;
}
