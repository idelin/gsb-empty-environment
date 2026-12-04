// cramfs-guard command line scanner.
//
// Exit codes:
//   0  no Error findings (warnings are reported but do not fail unless --strict)
//   1  validation found one or more blocking findings
//   2  usage / command-line error
//   3  image file could not be read

#include "cramfs_guard/cramfs_guard.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void printUsage(std::ostream& out, const char* program) {
    out << "Usage: " << program << " [options] <cramfs-image>\n"
        << "\n"
        << "Static CramFS firmware image safety validator.\n"
        << "\n"
        << "Options:\n"
        << "  --json                 emit a JSON report instead of text\n"
        << "  --strict               treat warnings (e.g. high ratio blocks)\n"
        << "                         as admission failures\n"
        << "  --max-depth <n>        maximum directory nesting depth (default 256)\n"
        << "  --ratio <x>            high expansion-ratio threshold (default 64.0)\n"
        << "  --no-crc               skip superblock CRC verification\n"
        << "  -h, --help             show this help\n"
        << "\n"
        << "Exit codes: 0 pass, 1 findings, 2 usage error, 3 read error.\n";
}

bool parseUnsigned(const std::string& text, std::uint64_t& value) {
    if (text.empty()) return false;
    try {
        std::size_t consumed = 0;
        unsigned long long parsed = std::stoull(text, &consumed, 10);
        if (consumed != text.size()) return false;
        value = static_cast<std::uint64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseDouble(const std::string& text, double& value) {
    if (text.empty()) return false;
    try {
        std::size_t consumed = 0;
        double parsed = std::stod(text, &consumed);
        if (consumed != text.size()) return false;
        value = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    using namespace cramfs_guard;

    Config config;
    bool asJson = false;
    std::string imagePath;

    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "-h" || arg == "--help") {
            printUsage(std::cout, argv[0]);
            return 0;
        } else if (arg == "--json") {
            asJson = true;
        } else if (arg == "--strict") {
            config.treatWarningsAsErrors = true;
        } else if (arg == "--no-crc") {
            config.verifyCrc = false;
        } else if (arg == "--max-depth") {
            if (index + 1 >= argc ||
                !parseUnsigned(argv[++index], config.maxRecursionDepth)) {
                std::cerr << "error: --max-depth requires a non-negative integer\n";
                printUsage(std::cerr, argv[0]);
                return 2;
            }
        } else if (arg == "--ratio") {
            if (index + 1 >= argc ||
                !parseDouble(argv[++index], config.highCompressionRatioThreshold) ||
                config.highCompressionRatioThreshold <= 0.0) {
                std::cerr << "error: --ratio requires a positive number\n";
                printUsage(std::cerr, argv[0]);
                return 2;
            }
        } else if (arg == "--") {
            if (index + 1 < argc) imagePath = argv[++index];
        } else if (arg.rfind('-', 0) == 0) {
            std::cerr << "error: unknown option '" << arg << "'\n";
            printUsage(std::cerr, argv[0]);
            return 2;
        } else if (imagePath.empty()) {
            imagePath = arg;
        } else {
            std::cerr << "error: unexpected extra argument '" << arg << "'\n";
            printUsage(std::cerr, argv[0]);
            return 2;
        }
    }

    if (imagePath.empty()) {
        std::cerr << "error: missing image path\n";
        printUsage(std::cerr, argv[0]);
        return 2;
    }

    Report report = validateFile(imagePath, config);

    if (asJson) {
        std::cout << report.toJson();
    } else {
        std::cout << report.toText();
    }

    if (report.find(IssueCode::IoError) != nullptr) return 3;
    if (report.errorCount() > 0) return 1;
    if (config.treatWarningsAsErrors && report.warningCount() > 0) return 1;
    return 0;
}
