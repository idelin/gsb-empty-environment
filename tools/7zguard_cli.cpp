#include "szguard/sevenzip_guard.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

void printUsage(const char* program) {
    std::cerr
        << "Usage: " << program << " [options] <archive.7z>\n"
        << "\n"
        << "Static 7-Zip (.7z) metadata vulnerability gate.\n"
        << "Exits 0 when the archive passes, 1 when a threat is found,\n"
        << "2 on usage/I/O errors.\n"
        << "\n"
        << "Options:\n"
        << "  --max-encoded-depth N   EncodedHeader nesting budget (default 8)\n"
        << "  --max-folder-ratio N    Per-folder unpack/pack ratio budget (default 1024)\n"
        << "  --max-total-ratio N     Aggregate ratio budget (default 1024)\n"
        << "  --max-next-header MB    NextHeader size cap in MiB (default 256)\n"
        << "  --no-crc                Skip CRC32 verification\n"
        << "  --allow-opaque          Treat non-COPY EncodedHeaders as warnings\n"
        << "  -h, --help              Show this help\n";
}

uint64_t parseU64(const std::string& text, const char* option) {
    try {
        size_t consumed = 0;
        unsigned long long value = std::stoull(text, &consumed, 10);
        if (consumed != text.size()) throw std::invalid_argument("trailing");
        return static_cast<uint64_t>(value);
    } catch (...) {
        std::cerr << "error: invalid value for " << option << ": " << text
                  << "\n";
        std::exit(2);
    }
}

}  // namespace

int main(int argc, char** argv) {
    szguard::Limits limits;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto needValue = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << name << " requires a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--max-encoded-depth") {
            limits.maxEncodedHeaderDepth =
                static_cast<uint32_t>(parseU64(needValue(arg.c_str()),
                                               "--max-encoded-depth"));
        } else if (arg == "--max-folder-ratio") {
            limits.maxFolderRatio =
                parseU64(needValue(arg.c_str()), "--max-folder-ratio");
        } else if (arg == "--max-total-ratio") {
            limits.maxTotalRatio =
                parseU64(needValue(arg.c_str()), "--max-total-ratio");
        } else if (arg == "--max-next-header") {
            limits.maxNextHeaderSize =
                parseU64(needValue(arg.c_str()), "--max-next-header") *
                (1024ULL * 1024ULL);
        } else if (arg == "--no-crc") {
            limits.verifyCrc32 = false;
        } else if (arg == "--allow-opaque") {
            limits.allowOpaqueEncodedHeaders = true;
        } else if (arg.rfind("-", 0) == 0) {
            std::cerr << "error: unknown option " << arg << "\n";
            printUsage(argv[0]);
            return 2;
        } else if (path.empty()) {
            path = arg;
        } else {
            std::cerr << "error: unexpected extra argument " << arg << "\n";
            return 2;
        }
    }

    if (path.empty()) {
        printUsage(argv[0]);
        return 2;
    }

    const szguard::Report report = szguard::scanFile(path, limits);
    if (report.issues.empty() && !report.accepted) {
        std::cerr << "error: scan did not produce a report\n";
        return 2;
    }

    for (const szguard::Issue& issue : report.issues) {
        std::cout << "[" << szguard::issueCodeName(issue.code) << "] "
                  << (issue.severity == szguard::Severity::Warning
                          ? "WARNING"
                          : "THREAT")
                  << " depth=" << issue.depth;
        if (issue.fileOffset != 0) {
            std::cout << " offset=0x" << std::hex << issue.fileOffset
                      << std::dec;
        }
        std::cout << " " << issue.message << "\n";
    }

    std::cout << report.summary() << "\n";
    std::cout << "file=" << path << " size=" << report.fileSize
              << " folders=" << report.folderCount
              << " packBytes=" << report.totalPackBytes
              << " unpackBytes=" << report.totalUnpackBytes << "\n";

    return report.accepted ? 0 : 1;
}
