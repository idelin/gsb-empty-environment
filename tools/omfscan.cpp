// omfscan - command-line front-end for the omf386 OMF-386 static detector.
//
// Usage:
//   omfscan [--json|--text] [--max-depth N] [--max-expanded-bytes N]
//           [--help] [--version] <omf-file|->
//
// With "-" the OMF stream is read from standard input. JSON is emitted on
// stdout by default. Exit codes: 0 = clean, 1 = vulnerabilities found,
// 2 = usage / input error.
#include "omf386/omf.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void print_help(const char* argv0) {
    std::cout
        << "omfscan - Intel OMF-386 raw byte stream vulnerability detector\n\n"
        << "Usage: " << argv0 << " [options] <omf-file|->\n\n"
        << "Options:\n"
        << "  --json                     Emit structured JSON report (default)\n"
        << "  --text                     Emit a human-readable finding list\n"
        << "  --max-depth N              Max LIDATA nested block depth (default 64)\n"
        << "  --max-expanded-bytes N     Max LIDATA expansion bytes (default 67108864)\n"
        << "  -h, --help                 Show this help\n"
        << "  -V, --version              Show version\n"
        << "\nExit codes: 0 = no error/critical findings; 1 = vulnerabilities;\n"
        << "            2 = usage or input error.\n";
}

std::vector<std::uint8_t> read_stdin() {
    std::vector<std::uint8_t> buffer;
    constexpr std::size_t kChunk = 1 << 16;
    std::vector<char> chunk(kChunk);
    while (std::cin) {
        std::cin.read(chunk.data(), static_cast<std::streamsize>(kChunk));
        std::streamsize got = std::cin.gcount();
        if (got > 0) {
            buffer.insert(buffer.end(),
                          reinterpret_cast<std::uint8_t*>(chunk.data()),
                          reinterpret_cast<std::uint8_t*>(chunk.data()) + got);
        }
        if (std::cin.eof()) break;
    }
    return buffer;
}

void print_text_report(const omf386::ScanReport& report) {
    std::cout << "OMF-386 scan: "
              << (report.source_name.empty() ? "<stdin>" : report.source_name)
              << " (" << report.total_bytes << " bytes, "
              << report.record_count << " records)\n";
    if (!report.io_error.empty()) {
        std::cout << "INPUT ERROR: " << report.io_error << "\n";
    }
    if (report.findings.empty()) {
        std::cout << "CLEAN: no structural or safety findings.\n";
        return;
    }
    std::cout << "Findings (" << report.findings.size() << "):\n";
    for (const omf386::Finding& f : report.findings) {
        std::cout << "  [" << omf386::severity_name(f.severity) << "] "
                  << f.code_name;
        if (f.record_index != 0) {
            std::cout << " record=" << f.record_index;
            if (f.record_type >= 0) {
                char buf[16];
                std::snprintf(buf, sizeof(buf), " type=0x%02X",
                              static_cast<unsigned>(f.record_type));
                std::cout << buf;
            }
            std::cout << " offset=" << f.file_offset;
        }
        std::cout << "\n      " << f.message << "\n";
        if (!f.details.empty()) {
            std::cout << "      details:";
            for (const auto& [key, value] : f.details) {
                std::cout << " " << key << "=" << value;
            }
            std::cout << "\n";
        }
    }
}

bool parse_u64_option(const std::string& text, std::uint64_t& out) {
    try {
        std::size_t consumed = 0;
        unsigned long long value = std::stoull(text, &consumed, 0);
        if (consumed != text.size()) return false;
        out = static_cast<std::uint64_t>(value);
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    omf386::ScanOptions options;
    bool text_output = false;
    std::string input_path;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_help(argv[0]);
            return 0;
        }
        if (arg == "-V" || arg == "--version") {
            std::cout << "omfscan 1.0.0 (omf386 detector, C++17)\n";
            return 0;
        }
        if (arg == "--json") {
            text_output = false;
        } else if (arg == "--text") {
            text_output = true;
        } else if (arg == "--max-depth") {
            if (++i >= argc) { std::cerr << "omfscan: --max-depth requires a value\n"; return 2; }
            std::uint64_t value = 0;
            if (!parse_u64_option(argv[i], value) || value == 0) {
                std::cerr << "omfscan: invalid --max-depth value\n"; return 2;
            }
            options.max_lidata_depth = static_cast<std::uint32_t>(value);
        } else if (arg == "--max-expanded-bytes") {
            if (++i >= argc) { std::cerr << "omfscan: --max-expanded-bytes requires a value\n"; return 2; }
            if (!parse_u64_option(argv[i], options.max_lidata_expanded_bytes) ||
                options.max_lidata_expanded_bytes == 0) {
                std::cerr << "omfscan: invalid --max-expanded-bytes value\n"; return 2;
            }
        } else if (arg.size() > 2 && arg.compare(0, 2, "--") == 0) {
            std::cerr << "omfscan: unknown option '" << arg << "'\n";
            return 2;
        } else if (input_path.empty()) {
            input_path = arg;
        } else {
            std::cerr << "omfscan: unexpected extra argument '" << arg << "'\n";
            return 2;
        }
    }

    if (input_path.empty()) {
        std::cerr << "omfscan: missing input file (use '-' for stdin)\n\n";
        print_help(argv[0]);
        return 2;
    }

    omf386::ScanReport report;
    if (input_path == "-") {
        std::vector<std::uint8_t> bytes = read_stdin();
        report = omf386::scan_bytes(bytes, options);
        report.source_name = "<stdin>";
    } else {
        report = omf386::scan_file(input_path, options);
    }

    if (text_output) {
        print_text_report(report);
    } else {
        std::cout << report.to_json();
    }

    if (!report.io_error.empty()) return 2;
    return report.clean() ? 0 : 1;
}
