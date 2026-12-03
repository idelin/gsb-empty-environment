// Validation suite 2: overlapping-priority shadowing / anti-penetration.
//
// The core safety scenario: a high-priority precise DROP rule for
// 10.0.0.1/32 must never be shadowed by a broad low-priority ALLOW megaflow
// cached for a neighboring packet 10.0.0.2. We assert that the derived
// mask retains a discriminating bit, that the high-rule packet falls outside
// the megaflow region, and that exhaustive region enumeration never changes
// the winner. The naive winner-mask-only cache is shown to penetrate.

#include "tss_test_util.hpp"

#include <string>
#include <vector>

using namespace tss;
using namespace tss_test;

namespace {

Rule makeRuleLocal(uint64_t id, int priority, const std::string& keyBits,
                   const std::string& maskBits, uint64_t action) {
    Rule rule;
    rule.id = id;
    rule.sequence = id;
    rule.priority = priority;
    rule.action = action;
    rule.key = Bits128::fromBitString(keyBits);
    rule.mask = Bits128::fromBitString(maskBits);
    return rule;
}

// Classic IPv4 five-tuple shadow scenario.
void testFiveTupleShadowBlocked() {
    Rule highDrop;
    highDrop.id = 1;
    highDrop.sequence = 1;
    highDrop.priority = 100;
    highDrop.action = 1; // DROP
    highDrop.tag = "high-priority-precise-drop-10.0.0.1";
    highDrop.key = encodeFiveTuple(FiveTuple{0x0A000001U, 0x08080808U, 6, 1234, 80});
    highDrop.mask = encodeFiveTupleMask(FiveTupleMask{}); // all fields exact

    Rule lowAllow;
    lowAllow.id = 2;
    lowAllow.sequence = 2;
    lowAllow.priority = 10;
    lowAllow.action = 0; // ALLOW
    lowAllow.tag = "low-priority-match-all-allow";
    lowAllow.key = encodeFiveTuple(FiveTuple{});
    lowAllow.mask = encodeFiveTupleMask(FiveTupleMask{
        0U, 0U, 0U, 0U, 0U}); // fully wildcarded

    std::vector<Rule> rules{highDrop, lowAllow};
    auto snapshot = TssSnapshot::build(rules, 1);

    const Bits128 packet =
        encodeFiveTuple(FiveTuple{0x0A000002U, 0x08080808U, 6, 1234, 80});
    const Bits128 highPacket =
        encodeFiveTuple(FiveTuple{0x0A000001U, 0x08080808U, 6, 1234, 80});

    const Rule* winner = snapshot->lookup(packet);
    TSS_CHECK(winner != nullptr);
    TSS_CHECK_EQ(winner->id, 2U);
    TSS_CHECK_EQ(winner->action, 0U);
    TSS_CHECK_EQ(bruteClassify(rules, packet), 2U);
    TSS_CHECK_EQ(bruteClassify(rules, highPacket), 1U);

    MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
    TSS_CHECK(mega.found);
    TSS_CHECK_EQ(mega.winnerId, 2U);
    TSS_CHECK_EQ(mega.blockersConsidered, 1U);
    TSS_CHECK(mega.safetyProven);
    TSS_CHECK_EQ(mega.stages.size(), 1U);

    const StageRecord& stage = mega.stages[0];
    TSS_CHECK_EQ(stage.ruleId, 1U);
    TSS_CHECK_EQ(stage.priority, 100);
    TSS_CHECK(stage.prunedByTrie);
    // 10.0.0.1 vs 10.0.0.2 differ in the two least significant bits of the
    // source address field -> global positions 30 and 31 in our layout.
    TSS_CHECK_EQ(stage.discriminating.popcount(), 2U);
    TSS_CHECK(stage.discriminating ==
              (Bits128::bitMask(30) | Bits128::bitMask(31)));
    TSS_CHECK_EQ(stage.stagedBit.popcount(), 1U);
    TSS_CHECK((stage.stagedBit & stage.discriminating).any());
    TSS_CHECK_EQ(mega.levels.size(), 1U);
    TSS_CHECK_EQ(mega.levels[0].prunedRuleIds.size(), 1U);
    TSS_CHECK_EQ(mega.levels[0].prunedRuleIds[0], 1U);

    // Exact minimization collapses the proof to a single retained bit.
    TSS_CHECK(mega.exactMinimum);
    TSS_CHECK_EQ(mega.mask.popcount(), 1U);
    TSS_CHECK((mega.mask & stage.discriminating).any());

    const MegaflowVerification verification = snapshot->verifyMegaflow(mega);
    TSS_CHECK(verification.safe);
    TSS_CHECK(verification.maskContainsWinnerMask);
    TSS_CHECK(verification.inclusionMinimal);
    TSS_CHECK_EQ(verification.uncoveredCount, 0U);

    // The precise high-priority packet must be outside the cached region.
    TSS_CHECK(!inMegaflowRegion(packet, mega.mask, highPacket));

    // Enumerate the four variants of the two differing src-IP low bits while
    // holding every other field at the packet value. Every variant that the
    // megaflow region admits must classify to the low ALLOW rule.
    for (unsigned lowBits = 0; lowBits < 4U; ++lowBits) {
        Bits128 variant = packet;
        variant.set(30, (lowBits >> 1) & 1U);
        variant.set(31, lowBits & 1U);
        if (inMegaflowRegion(packet, mega.mask, variant)) {
            TSS_CHECK_EQ_MSG(bruteClassify(rules, variant), 2U,
                             "a cached src-IP variant escaped to a higher rule");
        }
    }

    // Demonstrate the vulnerable naive cache: mask = winner's own mask only
    // (the match-all rule contributes no significant bits). It covers the
    // high packet and therefore would shadow the precise DROP rule.
    const Bits128 naiveMask = mega.winnerMask; // all zero here
    TSS_CHECK_EQ(naiveMask.popcount(), 0U);
    TSS_CHECK(inMegaflowRegion(packet, naiveMask, highPacket));
    TSS_CHECK_EQ((naiveMask & stage.discriminating).none() ? 1 : 0, 1);
    TSS_CHECK_EQ(bruteClassify(rules, highPacket), 1U); // naive cache would serve ALLOW
}

// Compact prefix-overlap scenario with a fully exhaustive 12-bit region.
void testCompactPrefixOverlapExhaustiveRegion() {
    Rule highDrop = makeRuleLocal(1, 100, "101010101010", "111111000000", 1);
    Rule midRedirect = makeRuleLocal(2, 50, "101010000000", "111100000000", 2);
    Rule lowAllow = makeRuleLocal(3, 10, "000000000000", "000000000000", 0);
    std::vector<Rule> rules{highDrop, midRedirect, lowAllow};
    auto snapshot = TssSnapshot::build(rules, 1);

    const Bits128 packet = Bits128::fromBitString("101011000000");
    const Bits128 highKey = Bits128::fromBitString("101010101010");

    TSS_CHECK_EQ(bruteClassify(rules, packet), 2U);
    const Rule* winner = snapshot->lookup(packet);
    TSS_CHECK(winner != nullptr);
    TSS_CHECK_EQ(winner->id, 2U);

    MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
    TSS_CHECK(mega.safetyProven);
    TSS_CHECK(mega.exactMinimum);
    // Winner mask = first 4 bits; the sole blocker difference is level 5
    // (first six prefix bits 101011 vs 101010). Minimal mask = {0,1,2,3,5}.
    TSS_CHECK_EQ(mega.mask.popcount(), 5U);
    TSS_CHECK(mega.mask == Bits128::fromBitString("111101000000"));

    const MegaflowVerification verification = snapshot->verifyMegaflow(mega);
    TSS_CHECK(verification.safe);
    TSS_CHECK(verification.inclusionMinimal);

    // Exhaustive enumeration of the 2^(12-5) = 128 cached packets.
    const std::vector<Bits128> region = enumerateRegion(packet, mega.mask, 12);
    TSS_CHECK_EQ(region.size(), 128U);
    for (const Bits128& candidate : region) {
        TSS_CHECK_EQ_MSG(bruteClassify(rules, candidate), 2U,
                         "exhaustive region packet changed winner");
    }

    // The high-priority rule's own packet is outside the region and still
    // classifies to the DROP rule on the linear table.
    TSS_CHECK(!inMegaflowRegion(packet, mega.mask, highKey));
    TSS_CHECK_EQ(bruteClassify(rules, highKey), 1U);
}

// Two independent higher-priority blockers whose discriminating bits are
// partially already supplied by the winner mask and otherwise need staging.
void testMultipleBlockersStagedCoverage() {
    Rule winner;
    winner.id = 3;
    winner.sequence = 3;
    winner.priority = 10;
    winner.action = 3;
    winner.key = Bits128::fromBitString("000000");
    winner.mask = Bits128::fromBitString("110000"); // retains first two bits

    Rule high;
    high.id = 1;
    high.sequence = 1;
    high.priority = 100;
    high.action = 1;
    high.key = Bits128::fromBitString("110000");
    high.mask = Bits128::fromBitString("111100");

    Rule mid;
    mid.id = 2;
    mid.sequence = 2;
    mid.priority = 50;
    mid.action = 2;
    mid.key = Bits128::fromBitString("001111");
    mid.mask = Bits128::fromBitString("001111");

    std::vector<Rule> rules{winner, high, mid};
    auto snapshot = TssSnapshot::build(rules, 1);
    const Bits128 packet = Bits128::fromBitString("001100");

    TSS_CHECK_EQ(bruteClassify(rules, packet), 3U);
    MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
    TSS_CHECK(mega.safetyProven);
    TSS_CHECK_EQ(mega.blockersConsidered, 2U);
    // Base winner mask {0,1} already discriminates the high rule (its diff
    // set is {0,1,2,3}); the mid rule needs one of {4,5}. Optimal mask is
    // {0,1,4}; the 12-char string "110010000000" has bits 0,1,4 set.
    TSS_CHECK_EQ(mega.mask.popcount(), 3U);
    TSS_CHECK(mega.mask == Bits128::fromBitString("110010000000"));

    const MegaflowVerification verification = snapshot->verifyMegaflow(mega);
    TSS_CHECK(verification.safe);
    TSS_CHECK(verification.inclusionMinimal);

    const std::vector<Bits128> region = enumerateRegion(packet, mega.mask, 6);
    TSS_CHECK_EQ(region.size(), 8U);
    for (const Bits128& candidate : region) {
        TSS_CHECK_EQ_MSG(bruteClassify(rules, candidate), 3U,
                         "multi-blocker region packet changed winner");
    }
}

} // namespace

int main() {
    testFiveTupleShadowBlocked();
    testCompactPrefixOverlapExhaustiveRegion();
    testMultipleBlockersStagedCoverage();
    return finishSuite("tss_shadow");
}
