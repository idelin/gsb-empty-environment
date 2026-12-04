// fuzz_driver.cpp - bounded randomized stress driver for the audit library.
//
// Usage: hdf5_audit_fuzz <fixture-dir> [iterations]
// Not part of the CTest suite; used to exercise memory safety and termination
// under random bytes and mutated valid images (preferably built with
// -fsanitize=address,undefined).

#include "hdf5_audit/hdf5_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(stream),
                               std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : ".";
    uint64_t iterations = argc > 2 ? std::strtoull(argv[2], nullptr, 10)
                                    : 20000;

    std::vector<std::vector<uint8_t>> seeds;
    std::error_code error;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory, error)) {
        if (entry.path().extension() == ".h5") {
            seeds.push_back(readFile(entry.path().string()));
        }
    }
    std::printf("seeds=%zu iterations=%llu\n", seeds.size(),
                static_cast<unsigned long long>(iterations));

    std::mt19937_64 rng(20261205);
    auto randBelow = [&](size_t bound) -> size_t {
        return bound == 0 ? 0 : static_cast<size_t>(rng() % bound);
    };

    for (uint64_t iteration = 0; iteration < iterations; ++iteration) {
        std::vector<uint8_t> buffer;
        int mode = static_cast<int>(iteration % 4);
        if (mode == 0 || seeds.empty()) {
            buffer.resize(randBelow(6000));
            for (uint8_t& byte : buffer) {
                byte = static_cast<uint8_t>(rng() & 0xff);
            }
        } else if (mode == 1) {
            buffer = seeds[randBelow(seeds.size())];
            size_t mutations = 1 + randBelow(10);
            for (size_t k = 0; k < mutations && !buffer.empty(); ++k) {
                buffer[randBelow(buffer.size())] =
                    static_cast<uint8_t>(rng() & 0xff);
            }
        } else if (mode == 2) {
            buffer = seeds[randBelow(seeds.size())];
            if (!buffer.empty()) {
                buffer.resize(randBelow(buffer.size() + 1));
            }
            for (size_t k = 0; k < 4 && !buffer.empty(); ++k) {
                buffer[randBelow(buffer.size())] =
                    static_cast<uint8_t>(rng() & 0xff);
            }
        } else {
            buffer = seeds[randBelow(seeds.size())];
            size_t position = buffer.empty() ? 0 : randBelow(buffer.size() + 1);
            size_t insertCount = randBelow(80);
            buffer.insert(buffer.begin() + static_cast<std::ptrdiff_t>(position),
                          insertCount, static_cast<uint8_t>(rng() & 0xff));
        }

        hdf5audit::Config config;
        if (iteration % 7 == 0) {
            config.maxContinuationDepth = 2;
            config.maxBTreeDepth = 2;
            config.maxObjectHeaders = 16;
            config.maxBTreeNodes = 64;
            config.maxMessagesPerStream = 64;
            config.maxFindings = 64;
        }

        hdf5audit::AuditReport report = hdf5audit::auditBytes(buffer, config);
        std::string json = report.toJson();
        std::string text = report.toText();
        if (iteration % 5000 == 0) {
            std::printf("iter=%llu size=%zu findings=%zu json=%zu\n",
                        static_cast<unsigned long long>(iteration), buffer.size(),
                        report.findings.size(), json.size());
        }
        (void)text;
    }

    std::printf("fuzz completed\n");
    return 0;
}
