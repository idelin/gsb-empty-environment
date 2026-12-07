// somgate command line interface for image admission services and operators.
//
// Exit codes:
//   0 - every audited container was ACCEPTed
//   1 - at least one container was REJECTed (malformed/attack-shaped)
//   2 - usage error or local I/O failure
//
// The tool only reads files; it never executes target images.

#include "somgate/som_gate.hpp"

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

void print_usage(std::ostream& out) {
    out <<
        "somgate " << somgate::version_string()
        << " - HP-UX SOM container static audit\n"
        "\n"
        "Usage: somgate [audit] [options] <file> [file...]\n"
        "\n"
        "Options:\n"
        "  --json              Print deterministic JSON report(s).\n"
        "  --jsonl             Print one compact JSON report per file.\n"
        "  --quiet             Print only '<path>: ACCEPT|REJECT' lines.\n"
        "  --max-records N     Max records per table (default 2000000).\n"
        "  --max-bytes N       Reject images larger than N bytes (0 = off).\n"
        "  --help, -h          Show this help.\n"
        "  --version           Print version.\n"
        "\n"
        "Exit status: 0 accept, 1 reject, 2 usage/IO error.\n";
}

bool parse_u64(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

void print_human(const std::string& path, const somgate::AuditReport& report) {
    std::cout << path << ": " << report.verdict_token << "\n";
    std::cout << "  " << report.to_line() << "\n";
    for (const somgate::Finding& finding : report.findings) {
        std::cout << "  [" << somgate::severity_token(finding.severity)
                  << "] " << finding.code;
        if (finding.offset != UINT64_MAX) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), " offset=0x%llx",
                          static_cast<unsigned long long>(finding.offset));
            std::cout << buffer;
        }
        if (finding.index != UINT64_MAX) {
            std::cout << " index=" << finding.index;
        }
        std::cout << " rule=" << finding.rule << "\n";
        std::cout << "      " << finding.detail << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> paths;
    somgate::AuditOptions options;
    bool as_json = false;
    bool as_jsonl = false;
    bool quiet = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "--version") {
            std::cout << "somgate " << somgate::version_string() << "\n";
            return 0;
        }
        if (arg == "audit") {
            continue;
        }
        if (arg == "--json") {
            as_json = true;
            continue;
        }
        if (arg == "--jsonl") {
            as_jsonl = true;
            continue;
        }
        if (arg == "--quiet") {
            quiet = true;
            continue;
        }
        if (arg == "--max-records" || arg == "--max-bytes") {
            if (i + 1 >= argc) {
                std::cerr << "somgate: " << arg << " requires a value\n";
                print_usage(std::cerr);
                return 2;
            }
            std::uint64_t value = 0;
            if (!parse_u64(argv[++i], value)) {
                std::cerr << "somgate: invalid numeric value for " << arg << "\n";
                return 2;
            }
            if (arg == "--max-records") {
                options.max_records_per_table = value;
            } else {
                options.max_file_bytes = value;
            }
            continue;
        }
        if (arg.rfind("--max-records=", 0) == 0) {
            std::uint64_t value = 0;
            if (!parse_u64(arg.substr(14), value)) {
                std::cerr << "somgate: invalid --max-records value\n";
                return 2;
            }
            options.max_records_per_table = value;
            continue;
        }
        if (arg.rfind("--max-bytes=", 0) == 0) {
            std::uint64_t value = 0;
            if (!parse_u64(arg.substr(12), value)) {
                std::cerr << "somgate: invalid --max-bytes value\n";
                return 2;
            }
            options.max_file_bytes = value;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            std::cerr << "somgate: unknown option: " << arg << "\n";
            print_usage(std::cerr);
            return 2;
        }
        paths.push_back(arg);
    }

    if (paths.empty()) {
        print_usage(std::cerr);
        return 2;
    }

    bool any_reject = false;
    bool any_error = false;
    std::vector<somgate::AuditReport> reports;
    reports.reserve(paths.size());

    for (const std::string& path : paths) {
        somgate::AuditReport report = somgate::audit_file(path, options);
        if (report.verdict == somgate::Verdict::Error) {
            any_error = true;
            std::cerr << "somgate: " << report.error_message << "\n";
            if (as_json) {
                std::cout << report.to_json() << "\n";
            }
            continue;
        }
        if (report.verdict == somgate::Verdict::Reject) {
            any_reject = true;
        }
        reports.push_back(std::move(report));

        if (as_jsonl) {
            std::cout << reports.back().to_json_compact() << "\n";
        } else if (as_json) {
            if (paths.size() == 1) {
                std::cout << reports.back().to_json();
            }
        } else if (quiet) {
            std::cout << path << ": " << reports.back().verdict_token << "\n";
        } else {
            print_human(path, reports.back());
        }
    }

    if (as_json && paths.size() > 1) {
        std::cout << '[';
        for (std::size_t i = 0; i < reports.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << reports[i].to_json_compact();
        }
        std::cout << "]\n";
    }

    if (any_error) {
        return 2;
    }
    return any_reject ? 1 : 0;
}
