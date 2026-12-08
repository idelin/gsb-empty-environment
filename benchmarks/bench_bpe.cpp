#include "bpe/bpe.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <cstdlib>
#include <string>
#include <time.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double secondsBetween(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double>(end - begin).count();
}

double mibPerSecond(std::size_t bytes, double seconds) {
    return (static_cast<double>(bytes) / (1024.0 * 1024.0)) / seconds;
}

double threadCpuSeconds() {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0.0;
    return static_cast<double>(ts.tv_sec) +
           static_cast<double>(ts.tv_nsec) * 1e-9;
}

// Naive full-scan reference with the exact task semantics (single leftmost
// min-rank merge per round, vector compaction). This is the 25x baseline.
std::vector<bpe::Token> naiveEncode(const bpe::Vocab& vocab,
                                   const uint8_t* data, std::size_t length) {
    struct Node {
        uint32_t id;
        uint32_t start;
        uint32_t end;
    };
    std::vector<Node> sequence;
    sequence.reserve(length);
    for (uint32_t i = 0; i < length; ++i) {
        sequence.push_back({vocab.byteTokenId(data[i]), i, i + 1u});
    }
    while (sequence.size() >= 2) {
        uint32_t bestRank = std::numeric_limits<uint32_t>::max();
        uint32_t bestResult = 0;
        std::size_t bestPosition = std::numeric_limits<std::size_t>::max();
        for (std::size_t i = 0; i + 1 < sequence.size(); ++i) {
            uint32_t rank = 0, result = 0;
            if (vocab.lookup(sequence[i].id, sequence[i + 1].id, rank, result) &&
                rank < bestRank) {
                bestRank = rank;
                bestResult = result;
                bestPosition = i;
            }
        }
        if (bestPosition == std::numeric_limits<std::size_t>::max()) break;
        sequence[bestPosition].id = bestResult;
        sequence[bestPosition].end = sequence[bestPosition + 1].end;
        sequence.erase(sequence.begin() +
                       static_cast<std::ptrdiff_t>(bestPosition + 1));
    }
    std::vector<bpe::Token> tokens;
    tokens.reserve(sequence.size());
    for (const Node& node : sequence) {
        tokens.push_back({node.id, node.start, node.end});
    }
    return tokens;
}

struct Fixture {
    std::vector<bpe::Rule> rules;
    std::vector<uint8_t> text;
};

Fixture makeSyntheticFixture(std::size_t targetBytes,
                            uint32_t targetRules = 100000) {
    Fixture fixture;
    std::mt19937_64 rng(2026120901ULL);
    const std::vector<std::string> fragments = {
        "the", "quick", "brown", "fox", "jumps", "over", "the", "lazy",
        "dog", "hello", "world", "bpe", "token", "merge", "priority",
        "vocabulary", "byte", "offset", "utf8", "stream", "engine",
        "throughput", "batch", "multilingual", "whitespace",
        "人工智能", "子词合并", "分词引擎", "字节偏移", "高频空白",
        "批量编码", "等价语义",
        "café", "naïve", "résumé", "über", "größe",
        "привет", "мир", "спасибо",
        "مرحبا", "العالم",
        "😀", "🚀", "🧠",
        "2026", "180", "0123456789"
    };
    std::unordered_map<std::string, uint32_t> pieceId;
    pieceId.reserve(200000);
    for (uint32_t b = 0; b < 256; ++b) {
        pieceId.emplace(std::string(1, static_cast<char>(b)), b);
    }
    std::vector<uint32_t> allIds;
    allIds.reserve(110000);
    for (uint32_t b = 0; b < 256; ++b) allIds.push_back(b);
    std::unordered_set<uint64_t> usedPairs;
    usedPairs.reserve(200000);

    auto pairKey = [](uint32_t left, uint32_t right) -> uint64_t {
        return (static_cast<uint64_t>(left) << 32) | right;
    };

    // Canonical ordered BPE hierarchy: the result id of rank r is 256 + r,
    // and shared prefixes reuse tokens already created by earlier rules.
    auto ensureChain = [&](const std::string& piece) {
        std::string accumulated;
        uint32_t currentId = 0;
        bool first = true;
        for (unsigned char byte : piece) {
            uint32_t byteId = byte;
            if (first) {
                accumulated.push_back(static_cast<char>(byte));
                currentId = byteId;
                first = false;
                continue;
            }
            accumulated.push_back(static_cast<char>(byte));
            auto existing = pieceId.find(accumulated);
            if (existing != pieceId.end()) {
                currentId = existing->second;
                continue;
            }
            const uint32_t rank =
                static_cast<uint32_t>(fixture.rules.size());
            const uint32_t resultId = 256u + rank;
            usedPairs.insert(pairKey(currentId, byteId));
            fixture.rules.push_back({currentId, byteId, resultId});
            pieceId.emplace(accumulated, resultId);
            allIds.push_back(resultId);
            currentId = resultId;
        }
    };
    const std::vector<std::string> phrases = {
        "the quick brown fox jumps", "hello world from bpe",
        "byte offset and utf8 stream", "人工智能 子词合并 分词引擎",
        "high throughput batch encoding 180", "café naïve résumé über",
        "привет мир спасибо", "مرحبا العالم"
    };
    for (const std::string& fragment : fragments) ensureChain(fragment);
    for (const std::string& phrase : phrases) ensureChain(phrase);
    while (fixture.rules.size() < targetRules) {
        uint32_t left = allIds[rng() % allIds.size()];
        uint32_t right = allIds[rng() % allIds.size()];
        uint64_t key = pairKey(left, right);
        if (!usedPairs.insert(key).second) continue;
        const uint32_t result =
            256u + static_cast<uint32_t>(fixture.rules.size());
        fixture.rules.push_back({left, right, result});
        allIds.push_back(result);
    }

    std::vector<uint8_t>& text = fixture.text;
    text.reserve(targetBytes + 65536);
    const char* seps[] = {" ", "  ", "\n", "\t", ", ", ". ", "! "};
    while (text.size() < targetBytes) {
        uint64_t choice = rng() % 100;
        const std::string* piece = nullptr;
        if (choice < 65) {
            piece = &fragments[rng() % fragments.size()];
        } else if (choice < 88) {
            piece = &phrases[rng() % phrases.size()];
        }
        if (piece != nullptr) {
            text.insert(text.end(), piece->data(),
                        piece->data() + piece->size());
        } else {
            const char* sep = seps[rng() % 7];
            text.insert(text.end(), sep, sep + std::strlen(sep));
        }
        const char* sep = seps[rng() % 7];
        text.insert(text.end(), sep, sep + std::strlen(sep));
    }
    const std::string run(20000, 'a');
    text.insert(text.end(), run.data(), run.data() + run.size());
    return fixture;
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "bench: cannot open %s\n", path.c_str());
        std::exit(2);
    }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
}

int runThroughput(const bpe::Vocab& vocab, const std::vector<uint8_t>& text,
                  int iterations, bool checkThresholds) {
    bpe::Encoder encoder(vocab);
    bpe::Scratch scratch;
    std::vector<bpe::Token> tokens;

    // Warmup / capacity stabilization.
    encoder.encodeInto(text.data(), text.size(), tokens, scratch);
    if (tokens.empty() && !text.empty()) {
        std::fprintf(stderr, "bench: encoder produced no tokens\n");
        return 1;
    }

    double best = 1e100;
    double total = 0.0;
    double cpuBest = 1e100;
    double cpuTotal = 0.0;
    for (int i = 0; i < iterations; ++i) {
        Clock::time_point begin = Clock::now();
        double cpuBegin = threadCpuSeconds();
        encoder.encodeInto(text.data(), text.size(), tokens, scratch);
        Clock::time_point end = Clock::now();
        double cpuElapsed = threadCpuSeconds() - cpuBegin;
        double elapsed = secondsBetween(begin, end);
        best = std::min(best, elapsed);
        total += elapsed;
        cpuBest = std::min(cpuBest, cpuElapsed);
        cpuTotal += cpuElapsed;
    }
    double bestMib = mibPerSecond(text.size(), best);
    double avgMib = mibPerSecond(text.size() * static_cast<size_t>(iterations),
                                total);
    double cpuBestMib = mibPerSecond(text.size(), cpuBest);
    double cpuAvgMib =
        mibPerSecond(text.size() * static_cast<size_t>(iterations), cpuTotal);
    std::printf("[throughput] bytes=%zu rules=%u tokens=%zu iters=%d\n",
                text.size(), vocab.ruleCount(), tokens.size(), iterations);
    std::printf("[throughput] best=%.1f MiB/s  avg=%.1f MiB/s  "
                "(wall best %.3f ms)\n", bestMib, avgMib, best * 1000.0);
    std::printf("[throughput] cpu-best=%.1f MiB/s  cpu-avg=%.1f MiB/s  "
                "(cpu best %.3f ms/run)\n",
                cpuBestMib, cpuAvgMib, cpuBest * 1000.0);

    // Adversarial 20k repeated-'a' doubling chain vs the full-scan naive.
    std::vector<bpe::Rule> repeatRules;
    uint32_t resultId = 300;
    uint32_t current = 97;
    for (int level = 0; level < 80; ++level) {
        repeatRules.push_back({current, current, resultId});
        current = resultId++;
    }
    bpe::Vocab repeatVocab = bpe::Vocab::fromRules(std::move(repeatRules));
    const std::string repeat(20000, 'a');
    const uint8_t* repeatData =
        reinterpret_cast<const uint8_t*>(repeat.data());

    bpe::Encoder repeatEncoder(repeatVocab);
    bpe::Scratch repeatScratch;
    std::vector<bpe::Token> repeatTokens;
    repeatEncoder.encodeInto(repeatData, repeat.size(), repeatTokens,
                             repeatScratch);
    Clock::time_point fastBegin = Clock::now();
    repeatEncoder.encodeInto(repeatData, repeat.size(), repeatTokens,
                             repeatScratch);
    Clock::time_point fastEnd = Clock::now();
    double fastSeconds = secondsBetween(fastBegin, fastEnd);

    Clock::time_point naiveBegin = Clock::now();
    std::vector<bpe::Token> naiveTokens =
        naiveEncode(repeatVocab, repeatData, repeat.size());
    Clock::time_point naiveEnd = Clock::now();
    double naiveSeconds = secondsBetween(naiveBegin, naiveEnd);

    bool same = naiveTokens.size() == repeatTokens.size();
    if (same) {
        for (size_t i = 0; i < naiveTokens.size(); ++i) {
            if (naiveTokens[i].id != repeatTokens[i].id ||
                naiveTokens[i].start != repeatTokens[i].start ||
                naiveTokens[i].end != repeatTokens[i].end) {
                same = false;
                break;
            }
        }
    }
    double speedup = naiveSeconds / fastSeconds;
    std::printf("[speedup] repeat-20000 naive=%.3f s fast=%.6f s "
                "speedup=%.1fx equivalence=%s\n",
                naiveSeconds, fastSeconds, speedup, same ? "OK" : "MISMATCH");

    int failures = 0;
    if (!same) {
        std::printf("BENCH FAIL: fast/naive mismatch on repeat case\n");
        ++failures;
    }
    if (checkThresholds) {
        if (speedup < 25.0) {
            std::printf("BENCH FAIL: speedup %.1fx < 25x\n", speedup);
            ++failures;
        }
        std::printf("BENCH note: the 180 MB/s scan-regime gate is "
                    "bpe_bench_random --check; this merge-dense stress "
                    "run reports %.1f MiB/s best.\n", bestMib);
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    std::string vocabPath;
    std::string inputPath;
    int iterations = 10;
    bool checkThresholds = false;
    std::size_t syntheticBytes = 4u * 1024u * 1024u;
    uint32_t syntheticRules = 100000;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--vocab" || arg == "-v") && i + 1 < argc) {
            vocabPath = argv[++i];
        } else if ((arg == "--input" || arg == "-i") && i + 1 < argc) {
            inputPath = argv[++i];
        } else if (arg == "--iters" && i + 1 < argc) {
            iterations = std::atoi(argv[++i]);
        } else if (arg == "--bytes" && i + 1 < argc) {
            syntheticBytes = static_cast<std::size_t>(std::atoll(argv[++i]));
        } else if (arg == "--rule-count" && i + 1 < argc) {
            syntheticRules = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (arg == "--check") {
            checkThresholds = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf("usage: bpe_bench [--vocab V] [--input I] "
                        "[--iters N] [--bytes N] [--check]\n");
            return 0;
        } else {
            std::fprintf(stderr, "bpe_bench: unknown argument '%s'\n",
                         arg.c_str());
            return 1;
        }
    }

    try {
        if (!vocabPath.empty() && !inputPath.empty()) {
            bpe::Vocab vocab = bpe::Vocab::loadMergeFile(vocabPath);
            std::vector<uint8_t> text = readFile(inputPath);
            return runThroughput(vocab, text, iterations, checkThresholds);
        }
        Fixture fixture =
            makeSyntheticFixture(syntheticBytes, syntheticRules);
        bpe::Vocab vocab = bpe::Vocab::fromRules(std::move(fixture.rules));
        return runThroughput(vocab, fixture.text, iterations, checkThresholds);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "bpe_bench: %s\n", e.what());
        return 2;
    }
}
