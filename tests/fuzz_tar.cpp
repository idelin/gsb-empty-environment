// Differential fuzzing for tarstream.
//
// Two build modes:
//   * default (libFuzzer target): exposes LLVMFuzzerTestOneInput and is linked
//     with -fsanitize=fuzzer,address,undefined where the runtime is available.
//   * TAR_STREAM_STANDALONE_FUZZ: a dependency-free deterministic driver used
//     by CTest and by the ASan/UBSan stress campaign. It generates random byte
//     streams (and optionally replays corpus files) and verifies that
//     whole-buffer, byte-at-a-time and fixed-7 feeding produce identical
//     canonical traces (metadata, payloads, error kinds and offsets).

#include "tar_test_util.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace tarstream;
using namespace tsu;

namespace {

bool checkInput(const std::uint8_t* data, std::size_t size) {
    if (size > (1u << 20)) return true;
    std::vector<std::uint8_t> archive(data, data + size);

    Trace whole = runTrace(archive, FeedStrategy::Whole);
    Trace bytewise = runTrace(archive, FeedStrategy::Byte);
    std::vector<std::string> diffs = diffTraces(whole, bytewise);
    if (!diffs.empty()) {
        for (const std::string& diff : diffs)
            std::cerr << "fuzz divergence (byte): " << diff << '\n';
        return false;
    }

    Trace sliced = runTrace(archive, FeedStrategy::Fixed7);
    diffs = diffTraces(whole, sliced);
    if (!diffs.empty()) {
        for (const std::string& diff : diffs)
            std::cerr << "fuzz divergence (fixed7): " << diff << '\n';
        return false;
    }
    return true;
}

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>());
}

int runStandalone(int argc, char** argv) {
    std::uint64_t iterations = 20000;
    std::uint64_t seed = 20261211;
    std::vector<std::string> corpus_paths;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << arg << '\n';
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--iterations") iterations = std::stoull(need());
        else if (arg == "--seed") seed = std::stoull(need());
        else if (arg == "--help") {
            std::cout << "usage: tar_fuzz_stress [--iterations N] [--seed S] "
                         "[corpus-file-or-dir...]\n";
            return 0;
        } else corpus_paths.push_back(arg);
    }

    std::mt19937_64 rng(seed);
    std::size_t checked = 0;

    auto check_bytes = [&](const std::vector<std::uint8_t>& bytes, const char* origin) {
        ++checked;
        if (!checkInput(bytes.data(), bytes.size())) {
            std::cerr << "fuzz input from " << origin << " of size " << bytes.size()
                      << " triggered a chunk-invariance violation\n";
            std::abort();
        }
    };

    // Replay supplied corpus files (directories are traversed one level).
    for (const std::string& path : corpus_paths) {
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(path, ec)) {
                if (entry.is_regular_file(ec)) {
                    std::vector<std::uint8_t> bytes = readFile(entry.path().string());
                    if (!bytes.empty()) check_bytes(bytes, entry.path().string().c_str());
                }
            }
        } else {
            std::vector<std::uint8_t> bytes = readFile(path);
            if (!bytes.empty()) check_bytes(bytes, path.c_str());
        }
    }

    for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
        // Bias toward small inputs where header/PAX/block framing edges live.
        std::size_t length;
        std::uint64_t bucket = rng() % 100;
        if (bucket < 40) length = rng() % 512;
        else if (bucket < 80) length = 512 + rng() % 4096;
        else length = rng() % 16384;

        std::vector<std::uint8_t> input(length);
        for (std::size_t i = 0; i < length; ++i)
            input[i] = static_cast<std::uint8_t>(rng() & 0xFFu);

        // Structured mutations of plausible tar prefixes increase the chance of
        // reaching PAX/sparse/EOF validation paths.
        if (length > 64 && rng() % 2 == 0) {
            static const std::uint8_t anchors[] = {0x78 /*x*/, 0x67 /*g*/, 0x53 /*S*/,
                                                   0x4C /*L*/, 0x32 /*2*/, 0x30 /*0*/};
            std::size_t type_pos = 156;
            if (type_pos < length) input[type_pos] = anchors[rng() % (sizeof(anchors) / sizeof(anchors[0]))];
            if (rng() % 3 == 0 && length > 160) {
                std::size_t field = 124 + (rng() % 12);  // size field region
                for (std::size_t k = 0; k < 8 && field + k < length; ++k)
                    input[field + k] = static_cast<std::uint8_t>(rng() & 0xFFu);
            }
        }
        check_bytes(input, "random");

        if ((iteration + 1) % 10000 == 0)
            std::cout << "fuzz progress: " << iteration + 1 << " iterations, " << checked
                      << " inputs checked\n";
    }

    std::cout << "fuzz stress OK: " << checked << " inputs (seed=" << seed << ")\n";
    return 0;
}

}  // namespace

#ifdef TAR_STREAM_STANDALONE_FUZZ
int main(int argc, char** argv) {
    return runStandalone(argc, argv);
}
#else
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    return checkInput(data, size) ? 0 : -1;
}
#endif
