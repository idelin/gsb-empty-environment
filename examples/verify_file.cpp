// verify_file.cpp
//
// Minimal integration example: reads a PE32+ file from disk and prints the
// CFG/XFG verification verdict. The library itself performs no file I/O;
// the embedding service owns byte acquisition and supplies a raw span.

#include <cstdio>
#include <fstream>
#include <vector>

#include "pe_guard_verify.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <pe32plus-image>\n",
                     argc > 0 ? argv[0] : "verify_file");
        return 2;
    }

    std::ifstream stream(argv[1], std::ios::binary);
    if (!stream) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                    std::istreambuf_iterator<char>());

    peguard::VerifyReport report = peguard::verify_pe32_guard(bytes);
    std::printf("verdict: %s\n", report.valid ? "ACCEPT" : "REJECT");
    std::printf("image_base=0x%llx size_of_image=0x%x guard_flags=0x%x "
                "extra_stride=%u xfg=%d\n",
                static_cast<unsigned long long>(report.image_base),
                report.size_of_image, report.guard_flags,
                report.extra_stride, static_cast<int>(report.xfg_enabled));
    std::printf("cf_function_entries=%llu long_jump_entries=%llu "
                "eh_continuation_entries=%llu\n",
                static_cast<unsigned long long>(
                    report.cf_function_table.entry_count),
                static_cast<unsigned long long>(
                    report.long_jump_table.entry_count),
                static_cast<unsigned long long>(
                    report.eh_continuation_table.entry_count));

    for (const peguard::Issue& issue : report.issues) {
        std::printf("  [%s] %s rva=0x%x %s\n",
                    issue.severity == peguard::IssueSeverity::kError
                        ? "error"
                        : "warn",
                    peguard::issue_code_name(issue.code), issue.rva,
                    issue.message.c_str());
    }
    return report.valid ? 0 : 1;
}
