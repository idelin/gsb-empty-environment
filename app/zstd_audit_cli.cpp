// Command-line front-end for the zstd_audit static library.
// Usage: zstd-audit [--max-window N] [--max-content N] [--allow-unused-bit]
//                   <file.zst> [more files...]
// Exit code 0 when every input is accepted, 1 when a finding is reported,
// 2 for usage / IO errors.
#include "zstd_audit/zstd_audit.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

std::uint64_t parse_size(const std::string& s) {
    if (s.empty()) return 0;
    char* end = nullptr;
    unsigned long long value = std::strtoull(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') return UINT64_MAX;
    return static_cast<std::uint64_t>(value);
}

void usage(std::ostream& out) {
    out << "usage: zstd-audit [options] <file.zst>...\n"
           "options:\n"
           "  --max-window <bytes>   window bomb cap (default 1073741824)\n"
           "  --max-content <bytes>  content-size bomb cap (default 4294967296)\n"
           "  --allow-unused-bit     do not reject FHD unused bit smuggling\n"
           "  -h, --help             show this help\n";
}

}  // namespace

int main(int argc, char** argv) {
    zstd_audit::Options options;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            usage(std::cout);
            return 0;
        } else if (arg == "--max-window") {
            if (++i >= argc) { std::cerr << "missing value for --max-window\n"; return 2; }
            options.max_window_bytes = parse_size(argv[i]);
            if (options.max_window_bytes == UINT64_MAX) { std::cerr << "bad --max-window\n"; return 2; }
        } else if (arg == "--max-content") {
            if (++i >= argc) { std::cerr << "missing value for --max-content\n"; return 2; }
            options.max_content_bytes = parse_size(argv[i]);
            if (options.max_content_bytes == UINT64_MAX) { std::cerr << "bad --max-content\n"; return 2; }
        } else if (arg == "--allow-unused-bit") {
            options.reject_unused_bit = false;
        } else {
            files.push_back(arg);
        }
    }

    if (files.empty()) {
        usage(std::cerr);
        return 2;
    }

    bool all_accepted = true;
    for (const std::string& path : files) {
        zstd_audit::Report report = zstd_audit::audit_file(path, options);
        std::cout << "===== " << path << " =====\n";
        std::cout << report.describe();
        if (!report.accepted) all_accepted = false;
    }
    return all_accepted ? 0 : 1;
}
