// Minimal gateway integration example: audit an untrusted WIM file before
// handing it to the unpacker.  Build against the installed static library:
//
//   clang++ -std=c++17 -I<prefix>/include examples/basic_audit.cpp \
//       <prefix>/lib/libwim_audit.a -o basic_audit
//
// or from the build tree:
//
//   clang++ -std=c++17 -Iinclude examples/basic_audit.cpp \
//       build/libwim_audit.a -o basic_audit

#include "wim_audit/wim_audit.h"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <image.wim>\n", argv[0]);
        return 2;
    }

    const std::string path = argv[1];
    wim_audit::AuditOptions options;  // default security policy
    wim_audit::AuditReport report = wim_audit::audit_file(path, options);

    // Machine-readable result for the gateway log / policy engine.
    std::fputs(report.to_json().c_str(), stdout);

    if (!report.valid) {
        for (const wim_audit::Finding& f : report.findings) {
            if (f.severity == wim_audit::Severity::Error) {
                std::fprintf(stderr, "reject %s at offset %s: %s\n",
                             wim_audit::code_to_string(f.code),
                             wim_audit::format_offset(f.offset).c_str(),
                             f.message.c_str());
            }
        }
        return 1;  // gateway must not unpack this image
    }
    std::printf("audit OK: %zu lookup resource(s), %llu metadata section(s)\n",
                report.resources.size(),
                static_cast<unsigned long long>(report.directory_sections_parsed));
    return 0;
}
