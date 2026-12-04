// hdf5_audit_cli.cpp - command line front-end for the admission library.
//
// Exit codes:
//   0  file accepted (no Error/Critical findings)
//   2  file rejected (dangerous / malformed findings, including I/O errors)
//   1  command line usage error

#include "hdf5_audit/hdf5_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

void printUsage(const char* program) {
    std::printf(
        "Usage: %s <hdf5-file> [options]\n"
        "Static HDF5 vulnerability scanner for the data admission service.\n\n"
        "Options:\n"
        "  --json                      emit JSON report instead of text\n"
        "  --max-chunk-bytes <n>       max logical chunk block size (bytes)\n"
        "  --max-ratio <r>             max declared compression ratio\n"
        "  --max-cont-depth <n>        max object-header continuation depth\n"
        "  --max-dataspace-rank <n>    max dataspace rank\n"
        "  --max-file-bytes <n>         max file size loaded by the scanner\n"
        "  -h, --help                  show this help\n\n"
        "Exit codes: 0 accepted, 2 rejected, 1 usage error.\n",
        program);
}

bool parseU64(const char* text, uint64_t& value) {
    if (text == nullptr || *text == '\0') return false;
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    bool jsonOutput = false;
    hdf5audit::Config config;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        auto nextValue = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: option '%s' requires a value\n",
                             argument.c_str());
                return nullptr;
            }
            return argv[++i];
        };
        if (argument == "-h" || argument == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (argument == "--json") {
            jsonOutput = true;
        } else if (argument.rfind("--max-chunk-bytes=", 0) == 0) {
            uint64_t parsed = 0;
            if (!parseU64(argument.c_str() + std::strlen("--max-chunk-bytes="),
                          parsed)) {
                std::fprintf(stderr, "error: invalid --max-chunk-bytes value\n");
                return 1;
            }
            config.maxChunkLogicalBytes = parsed;
        } else if (argument == "--max-chunk-bytes") {
            const char* value = nextValue();
            uint64_t parsed = 0;
            if (value == nullptr || !parseU64(value, parsed)) {
                std::fprintf(stderr, "error: invalid --max-chunk-bytes value\n");
                return 1;
            }
            config.maxChunkLogicalBytes = parsed;
        } else if (argument.rfind("--max-ratio=", 0) == 0) {
            char* end = nullptr;
            double ratio = std::strtod(
                argument.c_str() + std::strlen("--max-ratio="), &end);
            if (end == argument.c_str() + std::strlen("--max-ratio=") ||
                *end != '\0' || ratio <= 0.0) {
                std::fprintf(stderr, "error: invalid --max-ratio value\n");
                return 1;
            }
            config.maxCompressionRatio = ratio;
        } else if (argument == "--max-ratio") {
            const char* value = nextValue();
            if (value == nullptr) return 1;
            char* end = nullptr;
            double ratio = std::strtod(value, &end);
            if (end == value || *end != '\0' || ratio <= 0.0) {
                std::fprintf(stderr, "error: invalid --max-ratio value\n");
                return 1;
            }
            config.maxCompressionRatio = ratio;
        } else if (argument.rfind("--max-cont-depth=", 0) == 0) {
            uint64_t parsed = 0;
            if (!parseU64(argument.c_str() + std::strlen("--max-cont-depth="),
                          parsed)) {
                std::fprintf(stderr, "error: invalid --max-cont-depth value\n");
                return 1;
            }
            config.maxContinuationDepth = static_cast<uint32_t>(parsed);
        } else if (argument == "--max-cont-depth") {
            const char* value = nextValue();
            uint64_t parsed = 0;
            if (value == nullptr || !parseU64(value, parsed)) {
                std::fprintf(stderr, "error: invalid --max-cont-depth value\n");
                return 1;
            }
            config.maxContinuationDepth = static_cast<uint32_t>(parsed);
        } else if (argument.rfind("--max-dataspace-rank=", 0) == 0) {
            uint64_t parsed = 0;
            if (!parseU64(argument.c_str() + std::strlen("--max-dataspace-rank="),
                          parsed)) {
                std::fprintf(stderr, "error: invalid --max-dataspace-rank value\n");
                return 1;
            }
            config.maxDataspaceRank = static_cast<uint32_t>(parsed);
        } else if (argument == "--max-dataspace-rank") {
            const char* value = nextValue();
            uint64_t parsed = 0;
            if (value == nullptr || !parseU64(value, parsed)) {
                std::fprintf(stderr, "error: invalid --max-dataspace-rank value\n");
                return 1;
            }
            config.maxDataspaceRank = static_cast<uint32_t>(parsed);
        } else if (argument.rfind("--max-file-bytes=", 0) == 0) {
            uint64_t parsed = 0;
            if (!parseU64(argument.c_str() + std::strlen("--max-file-bytes="),
                          parsed)) {
                std::fprintf(stderr, "error: invalid --max-file-bytes value\n");
                return 1;
            }
            config.maxFileBytes = parsed;
        } else if (argument == "--max-file-bytes") {
            const char* value = nextValue();
            uint64_t parsed = 0;
            if (value == nullptr || !parseU64(value, parsed)) {
                std::fprintf(stderr, "error: invalid --max-file-bytes value\n");
                return 1;
            }
            config.maxFileBytes = parsed;
        } else {
            if (argument.size() >= 2 && argument[0] == '-' && argument[1] == '-') {
                std::fprintf(stderr, "error: unknown option '%s'\n",
                             argument.c_str());
                printUsage(argv[0]);
                return 1;
            }
            if (!path.empty()) {
                std::fprintf(stderr, "error: multiple input files specified\n");
                return 1;
            }
            path = argument;
        }
    }

    if (path.empty()) {
        printUsage(argv[0]);
        return 1;
    }

    hdf5audit::AuditReport report = hdf5audit::auditFile(path, config);
    if (jsonOutput) {
        std::fputs(report.toJson().c_str(), stdout);
    } else {
        std::fputs(report.toText().c_str(), stdout);
    }
    return report.accepted ? 0 : 2;
}
