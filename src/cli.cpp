// Command-line wrapper around pst::ndb::validateFile.
//
// Usage: pst_ndb_check [--help] <pst-file>
// Exit codes: 0 = clean, 1 = violations found, 2 = usage / IO error.

#include "pst/ndb_validator.h"

#include <iostream>
#include <string>

namespace {

void printUsage(const char* program) {
    std::cout << "Usage: " << program << " [--help] <pst-file>\n"
              << "\n"
              << "Static PST NDB layer security checker.\n"
              << "Exits 0 when the NDB structures are valid, 1 when\n"
              << "malicious or malformed structures are detected, and 2 on\n"
              << "usage or file-access errors.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        printUsage(argv[0]);
        return 2;
    }
    const std::string argument = argv[1];
    if (argument == "--help" || argument == "-h") {
        printUsage(argv[0]);
        return 0;
    }

    const pst::ndb::Report report = pst::ndb::validateFile(argument);
    std::cout << pst::ndb::formatReport(report);

    if (report.has(pst::ndb::IssueCode::FileOpenFailed)) {
        return 2;
    }
    return report.clean() ? 0 : 1;
}
