// Minimal host integration example: scan an image file and print a compact
// rule summary. Build via the project CMake target iso9660_quick_scan or
// compile directly against the installed iso9660_scan static library.

#include "iso9660scan/iso9660_scan.hpp"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: %s <image.iso>\n", argv[0]);
        return 2;
    }

    iso9660scan::ScanOptions options;
    const iso9660scan::ScanResult result = iso9660scan::scan_file(argv[1], options);
    if (!result.scanned) {
        std::fprintf(stderr, "failed to scan %s\n", argv[1]);
        return 2;
    }

    std::printf("image=%s size=%zu iso9660=%d findings=%zu\n", argv[1], result.image_size,
                static_cast<int>(result.iso9660_detected), result.findings.size());
    for (const iso9660scan::Finding& finding : result.findings) {
        std::printf("  [%s] %s — %s\n", iso9660scan::severity_name(finding.severity),
                    finding.rule.c_str(), finding.title.c_str());
    }
    return result.has_severity_at_least(iso9660scan::Severity::High) ? 1 : 0;
}
