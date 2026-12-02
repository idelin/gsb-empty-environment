// Command-line front-end for the chained-fixups audit library.
//
// Usage: macho_chain_audit [--help] <mach-o-file> [<mach-o-file> ...]
//
// Exit codes:
//   0  all inputs were audited and no error-severity findings were produced
//   1  at least one image contains tamper/malformation findings
//   2  usage or file I/O error

#include "gsb/chained_fixups_audit.hpp"

#include <iostream>
#include <string>

using gsb::chained_audit::AuditReport;
using gsb::chained_audit::auditMachOFile;
using gsb::chained_audit::formatReport;

namespace {

void printUsage(const char* program) {
    std::cout << "Usage: " << program << " [--help] <mach-o-file> [<mach-o-file> ...]\n"
              << "Offline auditor for 64-bit little-endian Mach-O LC_DYLD_CHAINED_FIXUPS.\n"
              << "Fat/universal files are audited slice by slice.\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    int exitCode = 0;
    int filesAudited = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string path = argv[i];
        if (path == "--help" || path == "-h") {
            printUsage(argv[0]);
            return 0;
        }

        const std::vector<AuditReport> reports = auditMachOFile(path);
        for (const AuditReport& report : reports) {
            std::cout << formatReport(report) << '\n';
            ++filesAudited;
            if (report.hasIssue(gsb::chained_audit::IssueCode::kFileReadError)) {
                exitCode = 2;
            } else if (report.hasErrors()) {
                exitCode = 1;
            }
        }
    }

    std::cout << "Audited " << filesAudited << " Mach-O slice(s); exit code "
              << exitCode << ".\n";
    return exitCode;
}
