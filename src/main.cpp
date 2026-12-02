// Command line front-end for the swf_abc_audit library.
//
// Usage:
//   swf_abc_scan [--abc] <file.swf|file.abc|-> [more files...]
//
// Exit codes: 0 = no findings, 1 = findings reported, 2 = usage/IO error.

#include "swf_abc/abc_audit.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>
#include <string>

namespace {

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    return std::vector<std::uint8_t>(
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>());
}

std::vector<std::uint8_t> readStdin() {
    std::vector<std::uint8_t> buffer;
    char chunk[4096];
    while (std::cin.read(chunk, sizeof(chunk)) || std::cin.gcount() > 0) {
        std::streamsize count = std::cin.gcount();
        buffer.insert(buffer.end(),
                      reinterpret_cast<std::uint8_t*>(chunk),
                      reinterpret_cast<std::uint8_t*>(chunk) + count);
    }
    return buffer;
}

int scanOne(const std::string& path, bool rawAbc, const swf_abc::AuditOptions& options) {
    swf_abc::AuditReport report;
    if (path == "-") {
        std::vector<std::uint8_t> bytes = readStdin();
        report = rawAbc ? swf_abc::auditAbc(bytes, options)
                        : swf_abc::auditSwf(bytes, options);
    } else {
        std::vector<std::uint8_t> bytes = readFile(path);
        if (bytes.empty()) {
            std::cerr << "error: cannot read '" << path << "' or file is empty\n";
            return 2;
        }
        report = rawAbc ? swf_abc::auditAbc(bytes, options)
                        : swf_abc::auditSwf(bytes, options);
    }

    std::cout << (path == "-" ? "<stdin>" : path) << ": ";
    if (report.clean) {
        std::cout << "CLEAN (" << report.blocks.size() << " ABC block(s) audited)\n";
        return 0;
    }
    std::cout << report.findings.size() << " finding(s)\n";
    for (const swf_abc::Finding& finding : report.findings) {
        std::cout << "  " << swf_abc::formatFinding(finding) << '\n';
    }
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    bool rawAbc = false;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--abc") {
            rawAbc = true;
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: swf_abc_scan [--abc] <file.swf|file.abc|-> [files...]\n";
            return 0;
        } else if (argument.rfind("--", 0) == 0) {
            std::cerr << "error: unknown option '" << argument << "'\n";
            return 2;
        } else {
            paths.push_back(argument);
        }
    }
    if (paths.empty()) {
        std::cerr << "usage: swf_abc_scan [--abc] <file.swf|file.abc|-> [files...]\n";
        return 2;
    }

    swf_abc::AuditOptions options;
    int worst = 0;
    for (const std::string& path : paths) {
        int result = scanOne(path, rawAbc, options);
        if (result == 2) return 2;
        worst = std::max(worst, result);
    }
    return worst;
}
