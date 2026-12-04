// Deterministic in-process mutation fuzzer for the scanner. Not part of the
// shipped pipeline; build with sanitizers and run against tests/data:
//   clang++ -std=c++17 -fsanitize=address,undefined -Iinclude \
//     tools/fuzz_scan.cpp build-asan/libopenexr_guard.a -o fuzz_scan
#include <openexr_guard/openexr_guard.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<std::uint8_t> buffer;
    if (!file) return buffer;
    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length > 0) {
        buffer.resize(static_cast<std::size_t>(length));
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(buffer.data()), length);
    }
    return buffer;
}

int main(int argc, char** argv) {
    const std::string directory = argc > 1 ? argv[1] : "tests/data";
    const unsigned long long iterations =
        argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 20000;

    std::vector<std::string> seeds;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.is_regular_file() && entry.path().extension() == ".exr") {
            seeds.push_back(entry.path().string());
        }
    }
    if (seeds.empty()) {
        std::fprintf(stderr, "no seed .exr files in %s\n", directory.c_str());
        return 2;
    }

    std::mt19937_64 rng(0x0E12A5EDULL);
    for (unsigned long long iteration = 0; iteration < iterations;
         ++iteration) {
        std::vector<std::uint8_t> buffer =
            readFile(seeds[rng() % seeds.size()]);
        if (buffer.empty()) continue;

        const int operations = 1 + static_cast<int>(rng() % 4);
        for (int operation = 0; operation < operations; ++operation) {
            const std::size_t position = rng() % buffer.size();
            switch (rng() % 6) {
            case 0:
                buffer[position] ^= static_cast<std::uint8_t>(rng() & 0xFFu);
                break;
            case 1:
                buffer[position] =
                    static_cast<std::uint8_t>(rng() & 0xFFu);
                break;
            case 2:
                if (buffer.size() > 1) {
                    buffer.resize(1 + rng() % buffer.size());
                }
                break;
            case 3:
                buffer.insert(buffer.begin() +
                                  static_cast<std::ptrdiff_t>(position),
                              static_cast<std::uint8_t>(rng() & 0xFFu));
                break;
            case 4: {
                const int count = 4 + static_cast<int>(rng() % 8);
                for (int i = 0; i < count && position + i < buffer.size();
                     ++i) {
                    buffer[position + i] =
                        static_cast<std::uint8_t>(rng() & 0xFFu);
                }
                break;
            }
            default:
                if (position + 8 <= buffer.size()) {
                    const std::uint64_t value = rng();
                    for (int i = 0; i < 8; ++i) {
                        buffer[position + i] =
                            static_cast<std::uint8_t>(
                                (value >> (8 * i)) & 0xFFu);
                    }
                }
                break;
            }
        }

        const openexr_guard::Report report =
            openexr_guard::scanBytes(buffer.data(), buffer.size());
        if (iteration % 5000 == 0) {
            std::printf("iteration %llu: %zu findings\n", iteration,
                         report.findings.size());
        }
    }
    std::printf("fuzz complete: %llu iterations\n", iterations);
    return 0;
}
