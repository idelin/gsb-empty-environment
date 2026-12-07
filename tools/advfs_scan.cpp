// advfs_scan.cpp - command line front-end for the AdvFS static detector.
//
// Usage:
//   advfs_scan <image.img> [--json|--text]
//                              [--expect-clean]
//                              [--require-code CODE] [--forbid-code CODE]
//
// Exit codes:
//   0  scan completed and all acceptance constraints passed
//   1  usage / unreadable image / fatal container error
//   2  acceptance constraint failed (missing required code / forbidden code /
//      findings present with --expect-clean)

#include "advfs/advfs.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(const char* program) {
    std::cerr << "Usage: " << program << " <image.img> [options]\n"
              << "Options:\n"
              << "  --json                 emit structured JSON (default)\n"
              << "  --text                 emit a human-readable report\n"
              << "  --expect-clean         exit 2 if any finding is reported\n"
              << "  --require-code CODE    exit 2 unless CODE is present (repeatable)\n"
              << "  --forbid-code CODE     exit 2 if CODE is present (repeatable)\n"
              << "  -h, --help             show this help\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string image_path;
    bool as_json = true;
    bool expect_clean = false;
    std::vector<std::string> required_codes;
    std::vector<std::string> forbidden_codes;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--json") {
            as_json = true;
        } else if (arg == "--text") {
            as_json = false;
        } else if (arg == "--expect-clean") {
            expect_clean = true;
        } else if (arg == "--require-code" || arg == "--forbid-code") {
            if (i + 1 >= argc) {
                std::cerr << "error: " << arg << " requires a code argument\n";
                printUsage(argv[0]);
                return 1;
            }
            const std::string code = argv[++i];
            if (arg == "--require-code") required_codes.push_back(code);
            else forbidden_codes.push_back(code);
        } else if (arg.rfind("--require-code=", 0) == 0) {
            required_codes.push_back(arg.substr(std::string("--require-code=").size()));
        } else if (arg.rfind("--forbid-code=", 0) == 0) {
            forbidden_codes.push_back(arg.substr(std::string("--forbid-code=").size()));
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "error: unknown option '" << arg << "'\n";
            printUsage(argv[0]);
            return 1;
        } else if (image_path.empty()) {
            image_path = arg;
        } else {
            std::cerr << "error: unexpected extra argument '" << arg << "'\n";
            printUsage(argv[0]);
            return 1;
        }
    }

    if (image_path.empty()) {
        printUsage(argv[0]);
        return 1;
    }

    const advfs::ScanResult result = advfs::scanFile(image_path);

    if (as_json) {
        std::cout << result.toJson(2) << '\n';
    } else {
        std::cout << result.toText();
    }

    if (!result.ok) {
        std::cerr << "advfs_scan: scan failed: " << result.error << "\n";
        return 1;
    }

    int exit_code = 0;
    for (const std::string& name : required_codes) {
        advfs::FindingCode code = advfs::FindingCode::Ok;
        if (!advfs::findingCodeFromName(name, code)) {
            std::cerr << "advfs_scan: unknown finding code '" << name << "'\n";
            return 1;
        }
        if (!result.has(code)) {
            std::cerr << "advfs_scan: required code " << name << " not found\n";
            exit_code = 2;
        }
    }
    for (const std::string& name : forbidden_codes) {
        advfs::FindingCode code = advfs::FindingCode::Ok;
        if (!advfs::findingCodeFromName(name, code)) {
            std::cerr << "advfs_scan: unknown finding code '" << name << "'\n";
            return 1;
        }
        if (result.has(code)) {
            std::cerr << "advfs_scan: forbidden code " << name << " was reported\n";
            exit_code = 2;
        }
    }
    if (expect_clean && !result.findings.empty()) {
        std::cerr << "advfs_scan: expected a clean image but "
                  << result.findings.size() << " finding(s) were reported\n";
        exit_code = 2;
    }
    return exit_code;
}
