// Command-line admission front-end for the spirv_audit library.
//
// Usage: spirv_audit_cli [--max-bound N] <shader.spv>
// Exit code: 0 = admitted (no issues), 1 = rejected, 2 = usage/IO error.

#include "spirv_audit/spirv_audit.hpp"

#include <cstdlib>
#include <limits>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

void printUsage(std::ostream& out, const char* program) {
    out << "Usage: " << program << " [--max-bound N] <shader.spv>\n"
        << "  Audits an untrusted SPIR-V binary with the static admission\n"
        << "  checker. Exit 0 means admissible; exit 1 means rejected;\n"
        << "  exit 2 means a usage or file error.\n";
}

std::string hex8(std::uint32_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << std::setw(8) << std::setfill('0') << value
           << std::dec;
    return stream.str();
}

} // namespace

int main(int argc, char** argv) {
    spirv_audit::AuditOptions options;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout, argv[0]);
            return 0;
        }
        if (argument == "--max-bound") {
            if (i + 1 >= argc) {
                std::cerr << "error: --max-bound requires a value\n";
                printUsage(std::cerr, argv[0]);
                return 2;
            }
            char* end = nullptr;
            unsigned long long value = std::strtoull(argv[++i], &end, 10);
            if (end == argv[i] || *end != '\0' || value == 0 ||
                value > std::numeric_limits<std::uint32_t>::max()) {
                std::cerr << "error: invalid --max-bound value: " << argv[i] << "\n";
                return 2;
            }
            options.max_id_bound = static_cast<std::uint32_t>(value);
            continue;
        }
        if (argument.rfind("--", 0) == 0) {
            std::cerr << "error: unknown option " << argument << "\n";
            printUsage(std::cerr, argv[0]);
            return 2;
        }
        if (!path.empty()) {
            std::cerr << "error: multiple input files specified\n";
            return 2;
        }
        path = argument;
    }

    if (path.empty()) {
        printUsage(std::cerr, argv[0]);
        return 2;
    }

    spirv_audit::Report report = spirv_audit::audit_file(path, options);

    std::cout << "SPIR-V admission report: " << path << "\n";
    std::cout << "  magic=" << hex8(report.magic)
              << " version=" << spirv_audit::version_to_string(report.version)
              << (report.byte_swapped ? " (byte-swapped input normalized)" : "")
              << " generator=" << hex8(report.generator)
              << " bound=" << report.bound
              << " instructions=" << report.instruction_count << "\n";

    if (report.accepted) {
        std::cout << "ADMIT: no policy violations found\n";
        return 0;
    }

    std::cout << "REJECT: " << report.issues.size() << " issue(s)\n";
    for (const spirv_audit::Issue& issue : report.issues) {
        std::cout << "  [" << spirv_audit::issue_code_name(issue.code) << "]";
        if (!issue.opcode.empty()) std::cout << " " << issue.opcode;
        std::cout << " (word_offset=" << issue.word_offset;
        if (issue.instruction_index !=
            std::numeric_limits<std::uint32_t>::max()) {
            std::cout << ", instruction=" << issue.instruction_index;
        }
        std::cout << ")\n    " << issue.detail << "\n";
    }
    return 1;
}
