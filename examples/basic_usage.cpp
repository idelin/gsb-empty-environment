// Minimal integration example: how an ingestion pipeline links against
// libcramfs_guard.a and gates admission on the validation report.
//
// Build with the project (target cramfs_guard_example), or manually:
//   clang++ -std=c++17 -Iinclude examples/basic_usage.cpp \
//       build/libcramfs_guard.a -o basic_usage

#include "cramfs_guard/cramfs_guard.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: " << argv[0] << " <cramfs-image>\n";
        return 2;
    }

    cramfs_guard::Config config;
    config.highCompressionRatioThreshold = 64.0;

    const cramfs_guard::Report report =
        cramfs_guard::validateFile(argv[1], config);

    std::cout << report.toText();

    for (const cramfs_guard::Issue& issue : report.issues) {
        if (issue.severity == cramfs_guard::Severity::Error) {
            std::cerr << "admission blocked: "
                      << cramfs_guard::issueCodeName(issue.code) << " at "
                      << issue.path << "\n";
        }
    }

    return report.acceptable(config.treatWarningsAsErrors) ? 0 : 1;
}
