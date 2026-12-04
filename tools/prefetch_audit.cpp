#include "prefetch_safety/prefetch_safety.hpp"

#include <iostream>
#include <string>

namespace {

void print_usage(const char* program) {
    std::cerr << "Usage: " << program << " [--json] [--help] <prefetch-file>\n";
    std::cerr << "Analyzes an uncompressed SCCA Prefetch file and reports structural security findings.\n";
}

}  // namespace

int main(int argc, char** argv) {
    bool json_output = false;
    std::string path;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "--help" || argument == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if (path.empty()) {
            path = argument;
        } else {
            std::cerr << "error: unexpected argument: " << argument << '\n';
            print_usage(argv[0]);
            return 2;
        }
    }

    if (path.empty()) {
        print_usage(argv[0]);
        return 2;
    }

    const prefetch_safety::Report report = prefetch_safety::analyze_file(path);
    if (json_output) {
        std::cout << prefetch_safety::to_json_report(report) << '\n';
    } else {
        std::cout << prefetch_safety::to_text_report(report);
    }

    if (report.has_code(prefetch_safety::FindingCode::FileReadError)) {
        return 2;
    }
    return report.has_severity_at_least(prefetch_safety::Severity::Error) ? 1 : 0;
}
