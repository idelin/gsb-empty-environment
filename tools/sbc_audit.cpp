#include "sbc/sbc.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>

namespace {

std::string readAll(std::istream& input) {
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

std::string readFile(const std::string& path) {
    if (path == "-" || path.empty()) {
        return readAll(std::cin);
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::cerr << "sbc_audit: cannot open file: " << path << '\n';
        std::exit(2);
    }
    return readAll(file);
}

const char* severityName(sbc::Severity severity) {
    switch (severity) {
        case sbc::Severity::Error:
            return "ERROR";
        case sbc::Severity::Warning:
            return "WARN ";
        case sbc::Severity::Info:
            return "INFO ";
    }
    return "?????";
}

void printFindings(const std::vector<sbc::Finding>& findings) {
    for (const sbc::Finding& finding : findings) {
        std::cout << "[" << severityName(finding.severity) << "] " << finding.code;
        if (!finding.header.empty()) {
            std::cout << " (" << finding.header << ")";
        }
        std::cout << ": " << finding.message << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    bool sdpOnly = false;
    std::string path;
    sbc::SipPolicy policy;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--sdp") {
            sdpOnly = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: sbc_audit [--sdp] [--allow-host <domain>] "
                         "<message-file|->\n"
                         "  Reads a raw SIP message (or raw SDP body with --sdp) "
                         "and prints the security verdict.\n"
                         "  --allow-host <domain>  Restrict Contact/Record-Route "
                         "targets to this host or its sub-domains.\n"
                         "Exit code: 0 = ALLOW, 1 = REJECT, 2 = usage/read error.\n";
            return 0;
        } else if (arg.rfind("--allow-host=", 0) == 0) {
            policy.contactHostAllowlist.push_back(
                arg.substr(std::string("--allow-host=").size()));
        } else if (arg == "--allow-host") {
            if (i + 1 >= argc) {
                std::cerr << "sbc_audit: --allow-host requires a domain argument\n";
                return 2;
            }
            policy.contactHostAllowlist.push_back(argv[++i]);
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "sbc_audit: unexpected argument: " << arg << '\n';
            return 2;
        }
    }

    const std::string bytes = readFile(path);

    if (sdpOnly) {
        const std::vector<sbc::Finding> findings = sbc::auditSdpBytes(bytes);
        printFindings(findings);
        const bool ok = !sbc::hasError(findings);
        std::cout << (ok ? "VERDICT: ALLOW\n" : "VERDICT: REJECT\n");
        return ok ? 0 : 1;
    }

    const sbc::TcpStreamResult result = sbc::auditTcpStream(bytes, policy);
    printFindings(result.findings);
    std::cout << (result.ok ? "VERDICT: ALLOW\n" : "VERDICT: REJECT\n");
    return result.ok ? 0 : 1;
}
