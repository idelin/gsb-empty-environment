// Minimal embedding example: link against hevc_guard and analyze an
// Annex-B file, printing the structured JSON report and a short alert list.
//
// Build with the project (HEVC_GUARD_BUILD_EXAMPLES=ON) or manually:
//   clang++ -std=c++17 -Iinclude examples/embed_example.cpp \
//       build/libhevc_guard.a -o embed_example

#include "hevc_guard/hevc_guard.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: hevc_guard_example <file.h265>\n";
        return 2;
    }

    hevc_guard::Analyzer analyzer;
    const hevc_guard::AnalysisResult result = analyzer.analyzeFile(argv[1]);

    std::cout << result.toJson() << '\n';
    for (const hevc_guard::Finding& finding : result.findings) {
        std::cerr << '[' << hevc_guard::severityName(finding.severity) << "] "
                  << finding.codeName << " (NALU#" << finding.naluIndex
                  << ", type=" << finding.naluType << "): "
                  << finding.message << '\n';
    }
    return result.ok() ? 0 : 1;
}
