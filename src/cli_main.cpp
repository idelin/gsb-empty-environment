#include "lmdb_audit/lmdb_audit.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_usage(std::ostream& out) {
    out <<
        "lmdb-audit — parse-before-map safety auditor for external LMDB data.mdb\n"
        "\n"
        "Usage: lmdb-audit [options] <data.mdb>\n"
        "\n"
        "Options:\n"
        "  --json                 emit a JSON report instead of human text\n"
        "  --max-depth N          max B-tree depth (default 64)\n"
        "  --max-file-mb N        max accepted file size in MiB (default 256)\n"
        "  --max-pages N          max pages inspected (default 2000000)\n"
        "  --no-warnings         suppress Severity::Warning findings\n"
        "  -h, --help             show this help\n"
        "  -v, --version          print version\n"
        "\n"
        "Exit codes:\n"
        "  0  image passed the audit (no error findings)\n"
        "  1  violations were reported\n"
        "  2  usage error or unreadable input file\n";
}

void print_version() {
    std::cout << "lmdb-audit 1.0.0 (lmdb_audit static library, C++17, stdlib only)\n";
}

bool parse_u64(const std::string& text, uint64_t& value) {
    if (text.empty()) return false;
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lmdb_audit;

    AuditOptions options;
    bool json = false;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need_value = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "lmdb-audit: option " << name << " requires a value\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "-v" || arg == "--version") {
            print_version();
            return 0;
        }
        if (arg == "--json") {
            json = true;
        } else if (arg == "--no-warnings") {
            options.report_warnings = false;
        } else if (arg == "--max-depth") {
            uint64_t value = 0;
            if (!parse_u64(need_value("--max-depth"), value) || value == 0 ||
                value > 100000) {
                std::cerr << "lmdb-audit: invalid --max-depth\n";
                return 2;
            }
            options.max_tree_depth = static_cast<uint32_t>(value);
        } else if (arg == "--max-file-mb") {
            uint64_t value = 0;
            if (!parse_u64(need_value("--max-file-mb"), value) || value == 0) {
                std::cerr << "lmdb-audit: invalid --max-file-mb\n";
                return 2;
            }
            options.max_file_bytes = value * 1024ull * 1024ull;
        } else if (arg == "--max-pages") {
            if (!parse_u64(need_value("--max-pages"), options.max_pages_visited) ||
                options.max_pages_visited == 0) {
                std::cerr << "lmdb-audit: invalid --max-pages\n";
                return 2;
            }
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "lmdb-audit: unknown option '" << arg << "'\n";
            print_usage(std::cerr);
            return 2;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "lmdb-audit: unexpected extra argument '" << arg << "'\n";
            return 2;
        }
    }

    if (path.empty()) {
        print_usage(std::cerr);
        return 2;
    }

    AuditReport report = audit_file(path, options);

    if (!report.load_ok) {
        std::cerr << (json ? report.to_json() : report.to_text());
        return 2;
    }

    std::cout << (json ? report.to_json() : report.to_text());
    return report.passed() ? 0 : 1;
}
