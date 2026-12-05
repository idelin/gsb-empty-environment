// Manual robustness/stress harness (not part of the default CTest suite):
// feeds randomized and mutated LMDB images through the public audit API and
// exercises report serialization.  Build with a sanitizer-instrumented
// lmdb_audit and run against samples/ to validate bounds safety.
//
//   clang++ -std=c++17 -fsanitize=address,undefined -g -O1 -I include \
//       tests/fuzz_harness.cpp build/liblmdb_audit.a -o fuzz_harness
//   ./fuzz_harness samples [iterations]
#include "lmdb_audit/lmdb_audit.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace lmdb_audit;

namespace {

std::vector<uint8_t> read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(input)),
                                 std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    std::string sample_dir = (argc > 1) ? argv[1] : "samples";
    uint64_t iterations = (argc > 2) ? std::stoull(argv[2]) : 200000;

    std::vector<std::vector<uint8_t>> bases;
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(sample_dir, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".mdb") {
            bases.push_back(read_file(entry.path()));
        }
    }
    std::cerr << "loaded " << bases.size() << " base samples; iterations=" << iterations
              << "\n";

    std::mt19937_64 rng(0x5eed1234ULL);
    for (uint64_t iteration = 0; iteration < iterations; ++iteration) {
        std::vector<uint8_t> buffer;
        if (rng() % 4 == 0 || bases.empty()) {
            size_t length = static_cast<size_t>(rng() % 30000);
            buffer.resize(length);
            for (uint8_t& byte : buffer) byte = static_cast<uint8_t>(rng() & 0xff);
        } else {
            buffer = bases[rng() % bases.size()];
            int mutations = 1 + static_cast<int>(rng() % 12);
            for (int m = 0; m < mutations; ++m) {
                int operation = static_cast<int>(rng() % 5);
                if (operation == 0 && !buffer.empty()) {
                    buffer.resize(rng() % (buffer.size() + 1));
                } else if (operation == 1) {
                    size_t added = rng() % 64;
                    for (size_t k = 0; k < added; ++k) {
                        buffer.push_back(static_cast<uint8_t>(rng() & 0xff));
                    }
                } else if (!buffer.empty()) {
                    size_t position = rng() % buffer.size();
                    buffer[position] = static_cast<uint8_t>(rng() & 0xff);
                }
            }
        }

        AuditOptions options;
        if (rng() % 3 == 0) options.max_tree_depth = static_cast<uint32_t>(1 + rng() % 200);
        if (rng() % 5 == 0) options.max_pages_visited = 1 + rng() % 5000;

        AuditReport report = audit_bytes(buffer.data(), buffer.size(), options);
        std::string json = report.to_json();
        std::string text = report.to_text();
        if (json.empty() || text.empty()) {
            std::cerr << "empty report at iteration " << iteration << "\n";
            return 2;
        }
        if (iteration % 50000 == 0) {
            std::cerr << "iteration " << iteration << " findings=" << report.findings.size()
                      << "\n";
        }
    }

    std::cout << "FUZZ OK (" << iterations << " iterations)\n";
    return 0;
}
