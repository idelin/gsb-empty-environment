#pragma once

#include <tss/tss.hpp>

#include <cstdint>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace tss_test {

struct Stats {
    int checks = 0;
    int failures = 0;
};

inline Stats& stats() {
    static Stats instance;
    return instance;
}

inline void failAt(const char* file, int line, const std::string& expression,
                   const std::string& detail) {
    ++stats().failures;
    std::cerr << "  FAIL " << file << ":" << line << "  " << expression;
    if (!detail.empty()) {
        std::cerr << "  [" << detail << "]";
    }
    std::cerr << '\n';
}

inline int finishSuite(const char* suiteName) {
    const Stats& current = stats();
    std::cout << "[" << suiteName << "] checks=" << current.checks
              << " failures=" << current.failures << '\n';
    return current.failures == 0 ? 0 : 1;
}

inline std::mt19937_64 makeRng(uint64_t seed) {
    return std::mt19937_64(seed);
}

// Random n-bit binary string; each bit is 1 with probability density.
inline std::string randomBitString(std::mt19937_64& rng, size_t bits, double density) {
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::string text(bits, '0');
    for (size_t i = 0; i < bits; ++i) {
        if (unit(rng) < density) {
            text[i] = '1';
        }
    }
    return text;
}

// Independent linear full-table oracle. The randomized cross-checks use
// globally unique priorities, so strict max-priority selection is enough.
inline uint64_t bruteClassify(const std::vector<tss::Rule>& rules,
                              const tss::Bits128& packet) {
    const tss::Rule* best = nullptr;
    for (const tss::Rule& rule : rules) {
        if (!tss::ruleMatchesPacket(rule, packet)) {
            continue;
        }
        if (best == nullptr || rule.priority > best->priority) {
            best = &rule;
        }
    }
    return best != nullptr ? best->id : 0;
}

// Enumerate every packet Q over the first `bits` positions that lies in the
// megaflow region anchored at `packet` under `mask`. Positions >= bits are
// assumed unused (all keys/masks zero there).
inline std::vector<tss::Bits128> enumerateRegion(const tss::Bits128& packet,
                                                const tss::Bits128& mask,
                                                size_t bits) {
    std::vector<size_t> freePositions;
    for (size_t p = 0; p < bits; ++p) {
        if (!mask.get(p)) {
            freePositions.push_back(p);
        }
    }
    const size_t freeCount = freePositions.size();
    const size_t combinationCount = size_t(1) << freeCount;
    std::vector<tss::Bits128> region;
    region.reserve(combinationCount);
    for (size_t code = 0; code < combinationCount; ++code) {
        tss::Bits128 candidate = packet;
        for (size_t i = 0; i < freeCount; ++i) {
            candidate.set(freePositions[i], ((code >> i) & 1ULL) != 0);
        }
        region.push_back(candidate);
    }
    return region;
}

struct ExhaustiveOptimum {
    bool found = false;
    size_t popcount = 0;
    tss::Bits128 mask;
};

// Brute-force the globally smallest mask over `bits` positions whose cache
// region classifies every enumerated packet to `winnerId` under the linear
// oracle. This is the independent minimality oracle for small spaces.
inline ExhaustiveOptimum exhaustiveOptimalMask(const std::vector<tss::Rule>& rules,
                                              const tss::Bits128& packet,
                                              uint64_t winnerId, size_t bits) {
    ExhaustiveOptimum optimum;
    optimum.popcount = bits + 1U;
    const size_t maskCount = size_t(1) << bits;
    for (size_t maskCode = 0; maskCode < maskCount; ++maskCode) {
        tss::Bits128 mask;
        size_t popcount = 0;
        for (size_t p = 0; p < bits; ++p) {
            if ((maskCode >> p) & 1ULL) {
                mask.setBit(p);
                ++popcount;
            }
        }
        bool sufficient = true;
        for (const tss::Bits128& candidate : enumerateRegion(packet, mask, bits)) {
            if (bruteClassify(rules, candidate) != winnerId) {
                sufficient = false;
                break;
            }
        }
        if (sufficient && popcount < optimum.popcount) {
            optimum.found = true;
            optimum.popcount = popcount;
            optimum.mask = mask;
        }
    }
    return optimum;
}

} // namespace tss_test

#define TSS_CHECK(condition)                                                                    \
    do {                                                                                        \
        ++::tss_test::stats().checks;                                                           \
        if (!(condition)) {                                                                     \
            ::tss_test::failAt(__FILE__, __LINE__, #condition, "");                             \
        }                                                                                       \
    } while (0)

#define TSS_CHECK_MSG(condition, detail)                                                       \
    do {                                                                                        \
        ++::tss_test::stats().checks;                                                           \
        if (!(condition)) {                                                                     \
            ::tss_test::failAt(__FILE__, __LINE__, #condition, (detail));                       \
        }                                                                                       \
    } while (0)

#define TSS_CHECK_EQ(actual, expected)                                                          \
    do {                                                                                        \
        ++::tss_test::stats().checks;                                                           \
        const auto& tssCheckActual = (actual);                                                  \
        const auto& tssCheckExpected = (expected);                                              \
        if (!(tssCheckActual == tssCheckExpected)) {                                             \
            std::ostringstream tssCheckStream;                                                  \
            tssCheckStream << #actual " != " #expected;                                         \
            ::tss_test::failAt(__FILE__, __LINE__, #actual " == " #expected,                    \
                               tssCheckStream.str());                                           \
        }                                                                                       \
    } while (0)

#define TSS_CHECK_EQ_MSG(actual, expected, detail)                                               \
    do {                                                                                        \
        ++::tss_test::stats().checks;                                                           \
        const auto& tssCheckActual = (actual);                                                  \
        const auto& tssCheckExpected = (expected);                                              \
        if (!(tssCheckActual == tssCheckExpected)) {                                             \
            std::ostringstream tssCheckStream;                                                  \
            tssCheckStream << #actual " != " #expected " (" << (detail) << ")";                 \
            ::tss_test::failAt(__FILE__, __LINE__, #actual " == " #expected,                    \
                                tssCheckStream.str());                                           \
        }                                                                                       \
    } while (0)
