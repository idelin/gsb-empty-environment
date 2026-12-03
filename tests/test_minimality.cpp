// Validation suite 3: Megaflow mask minimality.
//
// For hundreds of random small key spaces (3..7 bits), an independent
// exhaustive oracle enumerates every possible mask and every packet in each
// mask's cache region, finding the globally smallest mask that keeps the
// winner id stable. The library's exact derivation must reach the same
// popcount; the fast staged derivation must at least be safe and
// inclusion-minimal. A hand-built case proves the trie walk's staged bits
// are later redundancy-eliminated to a single optimal bit.

#include "tss_test_util.hpp"

#include <sstream>
#include <string>
#include <vector>

using namespace tss;
using namespace tss_test;

namespace {

void testRandomExhaustiveMinimality() {
    std::mt19937_64 rng = makeRng(0x123456789ABCDEF0ULL);
    constexpr int kTrials = 500;

    int evaluated = 0;
    int skippedNoWinner = 0;
    for (int trial = 0; trial < kTrials; ++trial) {
        const size_t bits = static_cast<size_t>(rng() % 5U) + 3U; // 3..7
        const size_t ruleCount = static_cast<size_t>(rng() % 8U) + 1U;

        std::vector<int> priorities(ruleCount);
        for (size_t i = 0; i < ruleCount; ++i) {
            priorities[i] = static_cast<int>(i);
        }
        std::shuffle(priorities.begin(), priorities.end(), rng);

        std::vector<Rule> rules;
        rules.reserve(ruleCount);
        for (size_t i = 0; i < ruleCount; ++i) {
            Rule rule;
            rule.id = i + 1U;
            rule.sequence = i;
            rule.key = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
            rule.mask = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
            rule.priority = priorities[i];
            rule.action = rule.id;
            rules.push_back(rule);
        }

        const Bits128 packet = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
        const uint64_t winnerId = bruteClassify(rules, packet);
        if (winnerId == 0U) {
            ++skippedNoWinner;
            continue;
        }
        ++evaluated;

        auto snapshot = TssSnapshot::build(rules, static_cast<uint64_t>(trial + 1));
        const Rule* tssWinner = snapshot->lookup(packet);
        TSS_CHECK(tssWinner != nullptr);
        TSS_CHECK_EQ(tssWinner->id, winnerId);

        // Independent global optimum over ALL masks and ALL region packets.
        const ExhaustiveOptimum optimum =
            exhaustiveOptimalMask(rules, packet, winnerId, bits);
        TSS_CHECK_MSG(optimum.found, "exhaustive oracle found no sufficient mask");

        // Exact library derivation must match the oracle's minimum popcount.
        MegaflowResult exact =
            snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
        TSS_CHECK(exact.found);
        TSS_CHECK(exact.exactMinimum);
        TSS_CHECK(exact.safetyProven);
        std::ostringstream exactDetail;
        exactDetail << "trial=" << trial << " bits=" << bits
                    << " winner=" << winnerId << " libPop=" << exact.mask.popcount()
                    << " optPop=" << optimum.popcount
                    << " rules=" << rules.size();
        TSS_CHECK_MSG(exact.mask.popcount() == optimum.popcount, exactDetail.str());

        // The exact mask itself must pass the end-to-end region enumeration.
        for (const Bits128& candidate : enumerateRegion(packet, exact.mask, bits)) {
            TSS_CHECK_EQ_MSG(bruteClassify(rules, candidate), winnerId,
                             "exact mask region check failed");
        }
        const MegaflowVerification exactVerify = snapshot->verifyMegaflow(exact);
        TSS_CHECK(exactVerify.safe);
        TSS_CHECK(exactVerify.inclusionMinimal);

        // Fast staged derivation is always safe and inclusion-minimal even
        // without exhaustive optimization.
        MegaflowResult fast = snapshot->deriveMegaflow(packet, MegaflowOptions{});
        TSS_CHECK(fast.found);
        TSS_CHECK(fast.safetyProven);
        const MegaflowVerification fastVerify = snapshot->verifyMegaflow(fast);
        TSS_CHECK(fastVerify.safe);
        TSS_CHECK_MSG(fastVerify.inclusionMinimal,
                      "staged mask is not inclusion-minimal");
        for (const Bits128& candidate : enumerateRegion(packet, fast.mask, bits)) {
            TSS_CHECK_EQ_MSG(bruteClassify(rules, candidate), winnerId,
                             "fast mask region check failed");
        }
    }

    std::cout << "  minimality random cases evaluated=" << evaluated
              << " skipped(no match)=" << skippedNoWinner << "\n";
    TSS_CHECK(evaluated > 100);
}

// The trie walk can stage bit 0 for an early blocker; a later stage bit 5
// also discriminates that blocker, so redundancy elimination collapses the
// staged {0,5} mask to the single optimal bit 5.
void testStagedRedundancyElimination() {
    Rule winner;
    winner.id = 3;
    winner.sequence = 3;
    winner.priority = 10;
    winner.action = 3;
    winner.key = Bits128::fromBitString("000000");
    winner.mask = Bits128::fromBitString("000000"); // match-all winner

    Rule earlyHigh;
    earlyHigh.id = 1;
    earlyHigh.sequence = 1;
    earlyHigh.priority = 100;
    earlyHigh.action = 1;
    earlyHigh.key = Bits128::fromBitString("000000");
    earlyHigh.mask = Bits128::fromBitString("111111");

    Rule laterMid;
    laterMid.id = 2;
    laterMid.sequence = 2;
    laterMid.priority = 50;
    laterMid.action = 2;
    laterMid.key = Bits128::fromBitString("000000");
    laterMid.mask = Bits128::fromBitString("000001"); // only level 5

    std::vector<Rule> rules{winner, earlyHigh, laterMid};
    auto snapshot = TssSnapshot::build(rules, 1);
    const Bits128 packet = Bits128::fromBitString("100001"); // differs at 0 and 5

    TSS_CHECK_EQ(bruteClassify(rules, packet), 3U);
    MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{});
    TSS_CHECK(mega.safetyProven);

    // Raw staged accumulation contains both first-divergence bits.
    TSS_CHECK(mega.stagedMask == (Bits128::bitMask(0) | Bits128::bitMask(5)));
    TSS_CHECK_EQ(mega.stages.size(), 2U);
    TSS_CHECK_EQ(mega.stages[0].firstDiffLevel, 0U);
    TSS_CHECK_EQ(mega.stages[1].firstDiffLevel, 5U);

    // Redundancy elimination removes level 0 (level 5 alone covers both
    // blockers: the early-high rule's discriminating set is {0,5}).
    TSS_CHECK_EQ(mega.redundantBitsRemoved.size(), 1U);
    TSS_CHECK_EQ(mega.redundantBitsRemoved[0], 0U);
    TSS_CHECK(mega.mask == Bits128::bitMask(5));
    TSS_CHECK_EQ(mega.mask.popcount(), 1U);

    const MegaflowVerification verification = snapshot->verifyMegaflow(mega);
    TSS_CHECK(verification.safe);
    TSS_CHECK(verification.inclusionMinimal);

    // Exact mode independently converges to the same single-bit optimum.
    MegaflowResult exact =
        snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
    TSS_CHECK(exact.exactMinimum);
    TSS_CHECK_EQ(exact.mask.popcount(), 1U);
    TSS_CHECK(exact.mask == Bits128::bitMask(5));

    const std::vector<Bits128> region = enumerateRegion(packet, mega.mask, 6);
    TSS_CHECK_EQ(region.size(), 32U); // 2^(6-1)
    for (const Bits128& candidate : region) {
        TSS_CHECK_EQ_MSG(bruteClassify(rules, candidate), 3U,
                         "redundancy case region changed winner");
    }
}

// Every retained bit of a minimal mask must be indispensable: removing any
// one turns the proof (and the exhaustive region classification) unsafe.
void testEveryRetainedBitIndispensable() {
    std::mt19937_64 rng = std::mt19937_64(0xABCDEF987654321ULL);
    for (int trial = 0; trial < 150; ++trial) {
        const size_t bits = static_cast<size_t>(rng() % 6U) + 3U; // 3..8
        const size_t ruleCount = static_cast<size_t>(rng() % 10U) + 2U;
        std::vector<int> priorities(ruleCount);
        for (size_t i = 0; i < ruleCount; ++i) {
            priorities[i] = static_cast<int>(i);
        }
        std::shuffle(priorities.begin(), priorities.end(), rng);

        std::vector<Rule> rules;
        for (size_t i = 0; i < ruleCount; ++i) {
            Rule rule;
            rule.id = i + 1U;
            rule.sequence = i;
            rule.key = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
            rule.mask = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
            rule.priority = priorities[i];
            rules.push_back(rule);
        }
        const Bits128 packet = Bits128::fromBitString(randomBitString(rng, bits, 0.5));
        const uint64_t winnerId = bruteClassify(rules, packet);
        if (winnerId == 0U) {
            continue;
        }
        auto snapshot = TssSnapshot::build(rules, 1);
        MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
        TSS_CHECK(mega.safetyProven);

        for (size_t p = 0; p < bits; ++p) {
            if (!mega.mask.get(p)) {
                continue;
            }
            Bits128 weakened = mega.mask;
            weakened.clearBit(p);
            bool stillRegionSafe = true;
            for (const Bits128& candidate : enumerateRegion(packet, weakened, bits)) {
                if (bruteClassify(rules, candidate) != winnerId) {
                    stillRegionSafe = false;
                    break;
                }
            }
            std::ostringstream detail;
            detail << "trial=" << trial << " removedBit=" << p;
            TSS_CHECK_MSG(!stillRegionSafe,
                          std::string("retained bit was dispensable: ") + detail.str());
        }
    }
}

} // namespace

int main() {
    testRandomExhaustiveMinimality();
    testStagedRedundancyElimination();
    testEveryRetainedBitIndispensable();
    return finishSuite("tss_minimality");
}
