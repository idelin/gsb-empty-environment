#include "ubifs_audit/ubifs_audit.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::uint32_t parseUnsigned(const std::string& value) {
    return static_cast<std::uint32_t>(std::stoul(value, nullptr, 0));
}

void printUsage(const char* program) {
    std::cerr << "Usage: " << program
              << " <ubifs-raw-leb-image> [--json] [--no-crc]\n"
                 "       [--leb-size=N] [--leb-count=N]\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    const std::string path = argv[1];
    bool json_output = false;
    ubifs_audit::Options options;

    for (int i = 2; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "--no-crc") {
            options.verify_crc = false;
        } else if (argument.rfind("--leb-size=", 0) == 0) {
            options.leb_size = parseUnsigned(argument.substr(11));
        } else if (argument == "--leb-size" && i + 1 < argc) {
            options.leb_size = parseUnsigned(argv[++i]);
        } else if (argument.rfind("--leb-count=", 0) == 0) {
            options.leb_count = parseUnsigned(argument.substr(12));
        } else if (argument == "--leb-count" && i + 1 < argc) {
            options.leb_count = parseUnsigned(argv[++i]);
        } else if (argument == "--help" || argument == "-h") {
            printUsage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown argument: " << argument << '\n';
            printUsage(argv[0]);
            return 2;
        }
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "Cannot open UBIFS image: " << path << '\n';
        return 2;
    }

    std::vector<std::uint8_t> image;
    image.assign(std::istreambuf_iterator<char>{input},
                 std::istreambuf_iterator<char>{});
    if (input.fail() && !input.eof()) {
        std::cerr << "Failed to read UBIFS image: " << path << '\n';
        return 2;
    }

    const ubifs_audit::Report report = ubifs_audit::analyzeImage(image, options);
    if (json_output) {
        std::cout << report.toJson() << '\n';
    } else {
        std::cout << report.toText();
    }

    return report.clean() ? 0 : 1;
}
