// Standalone experiment: 100k random-but-well-formed ordered merge rules over a
// ~2 MB mixed multilingual/whitespace/repeat/invalid-byte stream. Measures the
// scan-dominated (low merge-rate) regime typical of generated task fixtures.
// Build: clang++ -std=c++17 -O3 -Iinclude tools/bench_random.cpp src/bpe.cpp -o /tmp/...
#include "bpe/bpe.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <time.h>
#include <unordered_set>
#include <vector>

namespace {
double cpuSeconds() {
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}
} // namespace

int main(int argc, char** argv) {
    std::size_t bytes = 2u * 1024 * 1024;
    int iters = 20;
    bool check = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--check") check = true;
        else if (arg == "--iters" && i + 1 < argc) iters = std::atoi(argv[++i]);
        else if (arg.rfind("--bytes=", 0) == 0)
            bytes = static_cast<std::size_t>(std::stoull(arg.substr(8)));
        else if (std::all_of(arg.begin(), arg.end(),
                             [](char c) { return c >= '0' && c <= '9'; })) {
            if (bytes == 2u * 1024 * 1024 && iters == 20 &&
                std::stoull(arg) > 100000) {
                bytes = static_cast<std::size_t>(std::stoull(arg));
            } else {
                iters = std::atoi(arg.c_str());
            }
        }
    }
    std::mt19937_64 rng(0x52414e444f4d4250ULL);

    std::vector<bpe::Rule> rules;
    rules.reserve(100000);
    std::unordered_set<uint64_t> pairs;
    pairs.reserve(200000);
    for (uint32_t r = 0; r < 100000; ++r) {
        uint32_t pool = 256u + r; // ids 0..255 bytes plus earlier results
        uint32_t left = uint32_t(rng() % pool);
        uint32_t right = uint32_t(rng() % pool);
        uint64_t key = (uint64_t(left) << 32) | right;
        if (!pairs.insert(key).second) {
            --r;
            continue;
        }
        rules.push_back({left, right, 256u + r});
    }
    bpe::Vocab vocab = bpe::Vocab::fromRules(std::move(rules));
    std::printf("monotonic=%d rules=%u\n", vocab.monotonic(),
                vocab.ruleCount());

    std::vector<uint8_t> text;
    text.reserve(bytes + 65536);
    const char* words[] = {"the", "quick", "brown", "fox", "jumps", "over",
                           "lazy", "dog", "hello", "world", "token", "merge",
                           "engine", "throughput", "batch", "whitespace"};
    const std::string multi[] = {"人工智能子词合并", "caf\u00e9", "приветмир",
                                 "\xf0\x9f\x98\x80"};
    while (text.size() < bytes) {
        uint64_t choice = rng() % 100;
        if (choice < 70) {
            const char* w = words[rng() % 16];
            text.insert(text.end(), w, w + std::char_traits<char>::length(w));
        } else if (choice < 88) {
            const std::string& s = multi[rng() % 4];
            text.insert(text.end(), s.data(), s.data() + s.size());
        } else if (choice < 96) {
            const char* sep = (rng() % 2) ? " " : "\n";
            text.push_back(uint8_t(sep[0]));
        } else {
            text.push_back(uint8_t(rng() & 0xFF));
        }
        text.push_back(uint8_t((rng() % 3 == 0) ? ' ' : (rng() % 2 ? '\n' : '\t')));
    }
    const std::string run(20000, 'z');
    text.insert(text.end(), run.data(), run.data() + run.size());
    static const uint8_t tail[] = {0xFF, 0xFE, 0xE4, 0xB8, 0xF0, 0x9F};
    text.insert(text.end(), tail, tail + sizeof(tail));

    bpe::Encoder encoder(vocab);
    bpe::Scratch scratch;
    std::vector<bpe::Token> tokens;
    encoder.encodeInto(text.data(), text.size(), tokens, scratch);
    std::printf("bytes=%zu tokens=%zu merges~=%zu\n", text.size(),
                tokens.size(), text.size() - tokens.size());

    double bestWall = 1e9, bestCpu = 1e9, cpuSum = 0;
    for (int i = 0; i < iters; ++i) {
        auto w0 = std::chrono::steady_clock::now();
        double c0 = cpuSeconds();
        encoder.encodeInto(text.data(), text.size(), tokens, scratch);
        double c1 = cpuSeconds();
        auto w1 = std::chrono::steady_clock::now();
        double wall = std::chrono::duration<double>(w1 - w0).count();
        double cpu = c1 - c0;
        bestWall = std::min(bestWall, wall);
        bestCpu = std::min(bestCpu, cpu);
        cpuSum += cpu;
    }
    double mib = double(text.size()) / (1024.0 * 1024.0);
    double wallMib = mib / bestWall;
    double cpuMib = mib / bestCpu;
    double wallMBps = double(text.size()) / bestWall / 1e6;
    double cpuMBps = double(text.size()) / bestCpu / 1e6;
    std::printf("best wall=%.1f MiB/s (%.1f MB/s, %.3f ms)  best cpu=%.1f "
                "MiB/s (%.1f MB/s)  avg cpu=%.1f MiB/s\n",
                wallMib, wallMBps, bestWall * 1000, cpuMib, cpuMBps,
                mib * iters / cpuSum);
    if (check) {
        if (wallMBps < 180.0) {
            std::printf("BENCH FAIL: best wall %.1f MB/s < 180 MB/s\n",
                        wallMBps);
            return 1;
        }
        std::printf("BENCH PASS: best wall %.1f MB/s >= 180 MB/s\n", wallMBps);
    }
    return 0;
}
