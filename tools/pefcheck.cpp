#include "pef_security/pef.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& out, const char* program) {
    out << "Usage: " << program << " [options] <pef-container-file> [more files...]\n"
           "       " << program << " [options] -\n"
           "\n"
           "Static PEF (Preferred Executable Format) security analyzer.\n"
           "Reads raw big-endian container bytes and reports structural,\n"
           "PIData expansion and relocation-bytecode safety violations.\n"
           "\n"
           "Options:\n"
           "  --json                     Emit machine-readable JSON.\n"
           "  --strict-arch              Treat unknown architecture as an error.\n"
           "  --max-pidata <bytes>       Max PIData expansion per section (default 268435456).\n"
           "  --max-reloc-actions <n>    Max simulated relocation write actions (default 2000000).\n"
           "  --help, -h                 Show this help.\n"
           "\n"
           "Exit status: 0 no error/critical findings; 1 findings rejected; 2 usage/IO error.\n";
}

bool readAll(const std::string& path, std::vector<std::uint8_t>& bytes) {
    if (path == "-") {
        bytes.assign((std::istreambuf_iterator<char>(std::cin)),
                     std::istreambuf_iterator<char>());
        return true;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) return false;
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<std::size_t>(length));
    if (length > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), length)) {
        return false;
    }
    return true;
}

bool parseU64(const std::string& text, std::uint64_t& value) {
    try {
        std::size_t consumed = 0;
        value = std::stoull(text, &consumed, 0);
        return consumed == text.size();
    } catch (...) {
        return false;
    }
}

}  // namespace

int main(int argc, char** argv) {
    bool asJson = false;
    bool showHelp = false;
    pef::ScanOptions options;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            showHelp = true;
        } else if (arg == "--json") {
            asJson = true;
        } else if (arg == "--strict-arch") {
            options.strictArchitecture = true;
        } else if (arg == "--max-pidata" || arg == "--max-reloc-actions") {
            if (i + 1 >= argc) {
                std::cerr << "pefcheck: missing value for " << arg << '\n';
                return 2;
            }
            std::uint64_t value = 0;
            if (!parseU64(argv[++i], value)) {
                std::cerr << "pefcheck: invalid numeric value for " << arg << '\n';
                return 2;
            }
            if (arg == "--max-pidata") options.maxPidataExpansion = value;
            else options.maxRelocWriteActions = value;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "pefcheck: unknown option " << arg << '\n';
            printUsage(std::cerr, argv[0]);
            return 2;
        } else {
            paths.push_back(arg);
        }
    }

    if (showHelp || paths.empty()) {
        printUsage(std::cout, argv[0]);
        return showHelp ? 0 : 2;
    }

    int exitStatus = 0;
    for (const std::string& path : paths) {
        std::vector<std::uint8_t> bytes;
        if (!readAll(path, bytes)) {
            std::cerr << "pefcheck: cannot read container: " << path << '\n';
            exitStatus = 2;
            continue;
        }
        const pef::ScanResult result = pef::scanPeF(bytes, options);
        if (asJson) {
            std::cout << result.toJson() << '\n';
        } else {
            if (paths.size() > 1) std::cout << "== " << path << " ==\n";
            std::cout << result.report();
        }
        if (!result.safeToLoad()) exitStatus = 1;
    }
    return exitStatus;
}
