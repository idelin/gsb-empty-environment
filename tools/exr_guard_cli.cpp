// Command-line front-end for openexr_guard. Suitable for use as a pre-check
// in a moderation pipeline (exit code 0 = accepted, 1 = findings block,
// 2 = usage/I/O error).

#include <openexr_guard/openexr_guard.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void printJsonString(std::ostream& out, const std::string& value) {
    out << '"';
    for (char character : value) {
        const auto unsignedCharacter = static_cast<unsigned char>(character);
        switch (unsignedCharacter) {
        case '"':  out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (unsignedCharacter < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              unsignedCharacter);
                out << buffer;
            } else {
                out << character;
            }
        }
    }
    out << '"';
}

void printJsonReport(const std::string& path,
                     const openexr_guard::Report& report) {
    std::cout << "{\n";
    std::cout << "  \"file\": ";
    printJsonString(std::cout, path);
    std::cout << ",\n  \"magicValid\": "
              << (report.magicValid ? "true" : "false") << ",\n";
    std::cout << "  \"versionField\": " << report.versionField << ",\n";
    std::cout << "  \"fileSize\": " << report.fileSize << ",\n";
    std::cout << "  \"parts\": " << report.parts.size() << ",\n";
    std::cout << "  \"accepted\": " << (report.accepted() ? "true" : "false")
              << ",\n";
    std::cout << "  \"errorCount\": " << report.errorCount() << ",\n";
    std::cout << "  \"warningCount\": " << report.warningCount() << ",\n";
    std::cout << "  \"findings\": [";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const openexr_guard::Finding& finding = report.findings[i];
        if (i != 0) std::cout << ',';
        std::cout << "\n    {\n";
        std::cout << "      \"severity\": \""
                  << openexr_guard::severityName(finding.severity)
                  << "\",\n";
        std::cout << "      \"code\": \""
                  << openexr_guard::codeName(finding.code) << "\",\n";
        std::cout << "      \"message\": ";
        printJsonString(std::cout, finding.message);
        std::cout << ",\n      \"offset\": " << finding.offset << ",\n";
        std::cout << "      \"partIndex\": " << finding.partIndex << ",\n";
        std::cout << "      \"chunkIndex\": " << finding.chunkIndex << "\n";
        std::cout << "    }";
    }
    if (!report.findings.empty()) std::cout << "\n  ";
    std::cout << "]\n}\n";
}

std::uint64_t parseLimit(const std::string& text, const char* option) {
    try {
        std::size_t consumed = 0;
        const std::uint64_t value = std::stoull(text, &consumed);
        if (consumed != text.size()) {
            throw std::invalid_argument("trailing characters");
        }
        return value;
    } catch (...) {
        std::cerr << "exr_guard: invalid value for " << option << ": "
                  << text << "\n";
        std::exit(2);
    }
}

void printUsage(const char* program) {
    std::cerr
        << "Usage: " << program
        << " [options] <file.exr> [file.exr ...]\n"
        << "Static OpenEXR safety inspection (no pixel decompression).\n\n"
        << "Options:\n"
        << "  --json                 emit machine-readable JSON reports\n"
        << "  --strict               treat warnings as blocking (exit 1)\n"
        << "  --max-file-size N      max accepted file bytes (default "
           "268435456)\n"
        << "  --max-pixels N         max dataWindow pixel count per part "
           "(default 1073741824)\n"
        << "  --max-chunk-bytes N    max derived uncompressed chunk bytes "
           "(default 134217728)\n"
        << "  --max-chunks N         max offset-table entries per part "
           "(default 1000000)\n"
        << "  -h, --help             show this help\n";
}

} // namespace

int main(int argc, char** argv) {
    openexr_guard::Config config;
    bool jsonOutput = false;
    bool strict = false;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (argument == "--json") {
            jsonOutput = true;
        } else if (argument == "--strict") {
            strict = true;
        } else if (argument == "--max-file-size" && i + 1 < argc) {
            config.maxFileSize = parseLimit(argv[++i], "--max-file-size");
        } else if (argument == "--max-pixels" && i + 1 < argc) {
            config.maxPixelCount = parseLimit(argv[++i], "--max-pixels");
        } else if (argument == "--max-chunk-bytes" && i + 1 < argc) {
            config.maxChunkUncompressedBytes =
                parseLimit(argv[++i], "--max-chunk-bytes");
        } else if (argument == "--max-chunks" && i + 1 < argc) {
            config.maxChunkCount = parseLimit(argv[++i], "--max-chunks");
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "exr_guard: unknown option '" << argument << "'\n";
            printUsage(argv[0]);
            return 2;
        } else {
            paths.push_back(argument);
        }
    }

    if (paths.empty()) {
        printUsage(argv[0]);
        return 2;
    }

    int exitCode = 0;
    for (const std::string& path : paths) {
        const openexr_guard::Report report =
            openexr_guard::scanFile(path, config);

        bool ioError = false;
        for (const auto& finding : report.findings) {
            if (finding.code == openexr_guard::Code::IoError) ioError = true;
        }

        if (jsonOutput) {
            printJsonReport(path, report);
        } else {
            std::cout << "=== " << path << " ===\n" << report.text();
        }

        if (ioError) {
            exitCode = 2;
        } else if (report.hasErrors() ||
                   (strict && report.hasWarnings())) {
            exitCode = 1;
        }
    }
    return exitCode;
}
