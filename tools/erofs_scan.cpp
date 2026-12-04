#include "erofs_guard/erofs_guard.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void print_usage(std::ostream& output, const char* program) {
    output << "Usage: " << program << " [options] <erofs-image>\n"
           << "Options:\n"
           << "  --json                  Emit machine-readable JSON report.\n"
           << "  --max-depth <n>         Maximum directory nesting depth (default 128).\n"
           << "  --max-ratio <n>         Maximum logical/physical compression ratio (default 256).\n"
           << "  --max-name-bytes <n>    Maximum accepted file name length (default 255).\n"
           << "  --no-crc                Disable EROFS superblock CRC32C verification.\n"
           << "  -h, --help              Show this help.\n";
}

bool parse_u64(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(std::cerr, argv[0]);
        return 2;
    }

    erofs_guard::ScanOptions options;
    bool json_output = false;
    std::string image_path;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout, argv[0]);
            return 0;
        }
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "--no-crc") {
            options.verify_superblock_checksum = false;
        } else if (argument == "--max-depth" || argument == "--max-ratio" ||
                   argument == "--max-name-bytes") {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << argument << '\n';
                return 2;
            }
            std::uint64_t value = 0;
            if (!parse_u64(argv[++i], value)) {
                std::cerr << "Invalid numeric value for " << argument << '\n';
                return 2;
            }
            if (argument == "--max-depth") {
                options.max_directory_depth = value;
            } else if (argument == "--max-ratio") {
                options.max_compression_ratio = value;
            } else {
                options.max_file_name_bytes = static_cast<std::uint32_t>(value);
            }
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "Unknown option: " << argument << '\n';
            print_usage(std::cerr, argv[0]);
            return 2;
        } else if (image_path.empty()) {
            image_path = argument;
        } else {
            std::cerr << "Unexpected additional image path: " << argument << '\n';
            return 2;
        }
    }

    if (image_path.empty()) {
        print_usage(std::cerr, argv[0]);
        return 2;
    }

    const erofs_guard::ScanReport report = erofs_guard::scan_file(image_path, options);
    if (json_output) {
        std::cout << report.format_json() << '\n';
    } else {
        std::cout << report.format_text();
    }
    return report.safe() ? 0 : 1;
}
