#include "nft_audit/audit.hpp"
#include "nft_audit/parser.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

std::string readFile(const std::string& path) {
    std::ifstream input(path);
    if (!input.good()) {
        throw std::runtime_error("cannot open policy file: " + path);
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <policy.nft-audit>\n";
        return 2;
    }

    try {
        const std::string text = readFile(argv[1]);
        nft_audit::ParseResult parsed = nft_audit::parseNftAuditText(text);
        nft_audit::AuditReport report = nft_audit::auditPolicy(parsed.model);

        if (!parsed.diagnostics.issues.empty()) {
            std::cout << nft_audit::formatReport(parsed.diagnostics);
        }
        std::cout << nft_audit::formatReport(report);

        const bool failed = parsed.diagnostics.hasErrors() || report.hasErrors() ||
                            report.hasWarnings();
        return failed ? 1 : 0;
    } catch (const std::exception& exception) {
        std::cerr << "nft-audit: " << exception.what() << '\n';
        return 2;
    }
}
