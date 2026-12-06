// Minimal embedding example: link the cbfs_audit static library and audit a
// CBFS image supplied on the command line. Returns 0 for PASS, 1 for REJECT.
//
// Build via the project CMake target `cbfs-embed-example`, or manually:
//   clang++ -std=c++17 -I include examples/embed_example.cpp \
//       build/libcbfs_audit.a -o embed_example

#include "cbfs_audit/cbfs_audit.hpp"

#include <cstdlib>
#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <image.cbfs> [max-expansion-ratio]\n", argv[0]);
        return 2;
    }

    cbfs_audit::AuditOptions options;
    if (argc >= 3) {
        options.max_expansion_ratio = static_cast<std::uint64_t>(
            std::strtoull(argv[2], nullptr, 0));
    }

    const cbfs_audit::AuditResult result = cbfs_audit::auditFile(argv[1], options);
    std::fputs(result.report().c_str(), stdout);
    return result.accepted ? 0 : 1;
}
