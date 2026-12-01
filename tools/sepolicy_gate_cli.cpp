#include "sepolicy_gate/gate.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& out, const char* program) {
    out << "Usage: " << program << " [options] <policy-file> [<policy-file>...]\n"
        << "\n"
        << "SELinux TE policy gate: parses the structured TE matrix, expands\n"
        << "attributes/set differences, verifies neverallow baselines, searches\n"
        << "multi-hop domain-escalation paths, and audits permissive and MCS\n"
        << "category boundaries.\n"
        << "\n"
        << "Options:\n"
        << "  --json                      Emit a machine-readable JSON report.\n"
        << "  --dot                       Emit the information-flow graph as DOT.\n"
        << "  --whitelist a,b,c           Permissive-domain whitelist.\n"
        << "  --start a,b,c               Low-trust escape-search starts.\n"
        << "  --target a,b,c              Privileged escape targets.\n"
        << "  --restricted a,b,c          Restricted network-service domains.\n"
        << "  --max-depth N               Maximum escape path hops (default 8).\n"
        << "  --help                      Show this help.\n"
        << "\n"
        << "Exit codes: 0 gate passed; 1 policy violations found; 2 usage/IO error.\n";
}

std::vector<std::string> splitCsv(const std::string& value) {
    std::vector<std::string> parts;
    std::string current;
    for (char ch : value) {
        if (ch == ',') {
            if (!current.empty()) {
                parts.push_back(current);
            }
            current.clear();
        } else if (ch != ' ') {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

bool parsePositiveInt(const std::string& value, int& out) {
    if (value.empty()) {
        return false;
    }
    int parsed = 0;
    for (char ch : value) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        parsed = parsed * 10 + (ch - '0');
    }
    out = parsed;
    return true;
}

} // namespace

int main(int argc, char** argv) {
    sepgate::GateOptions options;
    std::vector<std::string> files;
    bool asJson = false;
    bool asDot = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto nextValue = [&](const char* optionName) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << optionName << " requires a value\n";
                std::exit(2);
            }
            return std::string(argv[++i]);
        };

        if (arg == "--help" || arg == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (arg == "--json") {
            asJson = true;
        } else if (arg == "--dot") {
            asDot = true;
        } else if (arg == "--whitelist") {
            options.permissiveWhitelist = splitCsv(nextValue("--whitelist"));
        } else if (arg == "--start") {
            options.startDomains = splitCsv(nextValue("--start"));
        } else if (arg == "--target") {
            options.privilegedDomains = splitCsv(nextValue("--target"));
        } else if (arg == "--restricted") {
            options.restrictedDomains = splitCsv(nextValue("--restricted"));
        } else if (arg == "--max-depth") {
            int depth = 0;
            if (!parsePositiveInt(nextValue("--max-depth"), depth) || depth <= 0) {
                std::cerr << "error: --max-depth must be a positive integer\n";
                return 2;
            }
            options.maxPathDepth = depth;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "error: unknown option '" << arg << "'\n";
            printUsage(std::cerr, argv[0]);
            return 2;
        } else {
            files.push_back(arg);
        }
    }

    if (files.empty()) {
        printUsage(std::cerr, argv[0]);
        return 2;
    }

    sepgate::GateReport report = sepgate::runGateFiles(files, options);

    if (asDot) {
        std::cout << sepgate::renderDot(report);
        return report.passed ? 0 : 1;
    }
    if (asJson) {
        std::cout << sepgate::renderJson(report);
        return report.passed ? 0 : 1;
    }
    std::cout << sepgate::renderTextReport(report);
    return report.passed ? 0 : 1;
}
