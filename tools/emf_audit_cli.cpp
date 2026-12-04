// Minimal command-line front-end for the emf_audit library.
// Usage: emf_audit_cli <file.emf> [--json]
// Exit codes: 0 = no Error/Critical findings, 1 = threats reported,
//             2 = usage / file read error.

#include "emf_audit/emf_audit.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: emf_audit_cli <file.emf> [--json]\n";
        return 2;
    }

    const std::string path = argv[1];
    bool as_json = false;
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--json") as_json = true;
    }

    const emf_audit::Report report = emf_audit::audit_emf_file(path);
    std::cout << (as_json ? report.to_json() : report.to_text());

    if (report.findings.size() == 1 &&
        report.findings.front().code == emf_audit::FindingCode::FileReadError) {
        return 2;
    }
    return report.has_threats() ? 1 : 0;
}
