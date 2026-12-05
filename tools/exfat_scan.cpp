// exfat_scan - command line front-end for the exfat_guard static detector.
// Usage: exfat_scan <image-path> [--no-backup] [--no-bitmap]
// Exit code 0 when no alerts, 1 when alerts were found, 2 on usage/IO error.

#include "exfat_guard/exfat_guard.hpp"

#include <cstdio>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: exfat_scan <exfat-image> [--no-backup] [--no-bitmap] "
                     "[--no-directories]\n";
        return 2;
    }

    std::string path = argv[1];
    exfat_guard::ScanOptions options;
    for (int i = 2; i < argc; ++i) {
        const std::string flag = argv[i];
        if (flag == "--no-backup") {
            options.verify_backup_boot = false;
        } else if (flag == "--no-bitmap") {
            options.analyze_allocation_bitmap = false;
        } else if (flag == "--no-directories") {
            options.analyze_directories = false;
        } else {
            std::cerr << "unknown option: " << flag << "\n";
            return 2;
        }
    }

    const exfat_guard::ScanReport report = exfat_guard::scan_file(path, options);
    std::cout << "image: " << path << "\n";
    std::cout << "size: " << report.image_size << " bytes, alerts: " << report.alerts.size()
              << "\n";

    for (const exfat_guard::Alert& alert : report.alerts) {
        std::cout << "[" << exfat_guard::severity_name(alert.severity) << "] "
                  << alert.code_name;
        if (!alert.path.empty()) {
            std::cout << " path=" << alert.path;
        }
        if (alert.cluster != 0) {
            std::cout << " cluster=" << alert.cluster;
        }
        if (alert.offset != 0) {
            std::printf(" offset=0x%llx", static_cast<unsigned long long>(alert.offset));
        }
        std::cout << "\n    " << alert.message << "\n";
    }

    if (!report.completed) {
        return 2;
    }
    return report.clean() ? 0 : 1;
}
