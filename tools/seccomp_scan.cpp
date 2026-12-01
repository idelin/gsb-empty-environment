// seccomp_scan: command-line front-end for the seccomp_verifier library.
//
// Usage: seccomp_scan [--strict-warnings] <raw-filter-file>
//        seccomp_scan [--strict-warnings] -   (read raw sock_filter bytes stdin)
//
// The input file is a raw array of little-endian 8-byte struct sock_filter
// records (the same blob passed to PR_SET_SECCOMP / seccomp(SECCOMP_SET_MODE_FILTER)
// after the sock_fprog header). Exit status: 0 = accepted, 1 = rejected,
// 2 = usage / I/O error.

#include "seccomp_verifier/seccomp_bpf.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace seccomp_verifier;

namespace {

void printUsage(const char *program) {
    std::printf(
        "Usage: %s [--strict-warnings] <raw-sock-filter-file|->\n"
        "  Parses a raw array of 8-byte struct sock_filter records and runs\n"
        "  structural validation plus symbolic seccomp bypass analysis.\n"
        "  Exit 0: filter accepted; 1: defects found; 2: usage/IO error.\n",
        program);
}

std::vector<std::uint8_t> readAll(const std::string &path) {
    if (path == "-") {
        return std::vector<std::uint8_t>(
            std::istreambuf_iterator<char>(std::cin),
            std::istreambuf_iterator<char>());
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "error: cannot open filter file: %s\n",
                     path.c_str());
        std::exit(2);
    }
    return std::vector<std::uint8_t>(
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>());
}

void printFinding(const Finding &f) {
    std::printf("[%s] %s", severityName(f.severity), f.codeName.c_str());
    if (f.instructionIndex != static_cast<std::size_t>(-1)) {
        std::printf(" (instruction %zu)", f.instructionIndex);
    }
    if (f.offset != 0 || f.code == FindingCode::AbsLoadMisaligned ||
        f.code == FindingCode::AbsLoadOutOfRange) {
        std::printf(" (offset %u)", f.offset);
    }
    std::printf("\n    %s\n", f.message.c_str());

    if (!f.syscallName.empty()) {
        std::printf("    context: syscall=%s arch=0x%08x nr=%u (0x%08x)",
                    f.syscallName.c_str(), f.arch, f.nr, f.nr);
        if (f.argIndex >= 0) {
            std::printf(" arg=%d", f.argIndex);
        }
        std::printf("\n");
    }

    const BypassWitness &w = f.witness;
    if (!w.path.empty()) {
        std::printf("    verified witness: ret=0x%08x arch=0x%08x nr=%u\n",
                    w.returnValue, w.input.arch(), w.input.nr());
        std::printf("    concrete path:");
        for (std::size_t pc : w.path) {
            std::printf(" %zu", pc);
        }
        std::printf("\n    seccomp_data words:");
        for (std::uint32_t word : w.input.words) {
            std::printf(" %08x", word);
        }
        std::printf("\n");
    }
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }

    bool strictWarnings = false;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "-h" || argument == "--help") {
            printUsage(argv[0]);
            return 0;
        }
        if (argument == "--strict-warnings") {
            strictWarnings = true;
            continue;
        }
        if (!path.empty()) {
            std::fprintf(stderr, "error: unexpected extra argument: %s\n",
                         argument.c_str());
            printUsage(argv[0]);
            return 2;
        }
        path = argument;
    }

    if (path.empty()) {
        printUsage(argv[0]);
        return 2;
    }

    const std::vector<std::uint8_t> bytes = readAll(path);
    const Report report = verifyRawBytes(bytes);

    std::printf("Seccomp-BPF static verification report\n");
    std::printf("  %s\n", report.summary().c_str());
    if (report.findings.empty()) {
        std::printf("  no findings\n");
    }
    for (const Finding &f : report.findings) {
        printFinding(f);
    }

    bool hasWarning = false;
    for (const Finding &f : report.findings) {
        if (f.severity == Severity::Warning) {
            hasWarning = true;
        }
    }

    if (report.accepted() && !(strictWarnings && hasWarning)) {
        std::printf("VERDICT: ACCEPT\n");
        return 0;
    }
    std::printf("VERDICT: REJECT (error findings=%s, warnings=%s, "
                "strict_warnings=%s)\n",
                report.hasErrors() ? "yes" : "no", hasWarning ? "yes" : "no",
                strictWarnings ? "yes" : "no");
    return 1;
}
