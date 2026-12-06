// Command-line front-end for fits_guard: validates a FITS file and prints
// the diagnostic report. Exit code 0 = accepted, 1 = blocked/invalid,
// 2 = usage or I/O error. This is a thin wrapper over the embeddable API.

#include "fits_guard/fits_guard.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using u64 = std::uint64_t;

void printUsage(const char* program) {
    std::cerr << "Usage: " << program
              << " <file.fits> [--max-declared-bytes N] "
                 "[--max-input-bytes N] [--max-axes N] "
                 "[--allow-unknown-extensions]\n";
}

u64 parseNumber(const std::string& text) {
    return static_cast<u64>(std::strtoull(text.c_str(), nullptr, 10));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 2;
    }
    std::string path = argv[1];
    if (path == "-h" || path == "--help") {
        printUsage(argv[0]);
        return 0;
    }

    fitsguard::Options options;
    for (int i = 2; i < argc; ++i) {
        std::string argument = argv[i];
        auto requireValue = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Option " << name << " requires a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (argument == "--max-declared-bytes") {
            options.max_declared_data_bytes =
                parseNumber(requireValue("--max-declared-bytes"));
        } else if (argument == "--max-input-bytes") {
            options.max_input_bytes =
                parseNumber(requireValue("--max-input-bytes"));
        } else if (argument == "--max-axes") {
            options.max_axes =
                static_cast<std::uint32_t>(parseNumber(requireValue("--max-axes")));
        } else if (argument == "--allow-unknown-extensions") {
            options.allow_unknown_extensions = true;
        } else {
            std::cerr << "Unknown argument: " << argument << "\n";
            printUsage(argv[0]);
            return 2;
        }
    }

    fitsguard::Report report = fitsguard::validateFile(path, options);
    std::cout << report.describe();

    if (!report.errors.empty() &&
        report.errors[0].code == fitsguard::ErrorCode::IoError &&
        report.hdus.empty()) {
        return 2;
    }
    return report.valid ? 0 : 1;
}
