// hevcguard: small command-line front-end for the hevc_guard static library.
// Usage: hevcguard [--json] <file.h265> [<file> ...]
//        hevcguard [--json] -        (read Annex-B bytes from stdin)

#include "hevc_guard/hevc_guard.hpp"

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace hevc_guard;

namespace {

std::vector<std::uint8_t> readStdin() {
    std::vector<std::uint8_t> buffer;
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    const std::string content = ss.str();
    buffer.assign(content.data(), content.data() + content.size());
    return buffer;
}

}  // namespace

int main(int argc, char** argv) {
    bool jsonOutput = false;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") {
            jsonOutput = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "hevcguard - HEVC Annex-B static security analyzer\n"
                      << "Usage: hevcguard [--json] <file.h265> [...] \n"
                      << "       hevcguard [--json] -   (read stdin)\n";
            return 0;
        } else {
            paths.push_back(arg);
        }
    }

    Analyzer analyzer;
    bool anyError = false;
    if (paths.empty()) {
        const std::vector<std::uint8_t> data = readStdin();
        const AnalysisResult result = analyzer.analyze(data);
        anyError = !result.ok();
        if (jsonOutput) {
            std::cout << result.toJson() << '\n';
        } else {
            std::cout << result.reportText();
        }
    } else {
        for (const std::string& path : paths) {
            AnalysisResult result =
                (path == "-") ? analyzer.analyze(readStdin())
                              : analyzer.analyzeFile(path);
            anyError = anyError || !result.ok();
            if (jsonOutput) {
                std::cout << "{\"file\":\"" << path << "\",\"result\":"
                          << result.toJson() << "}\n";
            } else {
                std::cout << "=== " << path << " ===\n";
                std::cout << result.reportText();
            }
        }
    }
    return anyError ? 1 : 0;
}
