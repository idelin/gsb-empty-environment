// Validation suite 1: mask-fingerprint grouping, priority-descending tuple
// scan with early-stop pruning, and randomized linear full-table 对拍.

#include "tss_test_util.hpp"

#include <chrono>
#include <string>
#include <vector>

using namespace tss;
using namespace tss_test;

namespace {

Rule makeRule(uint64_t id, int priority, const std::string& keyBits,
              const std::string& maskBits, uint64_t action = 0,
              uint64_t sequence = 0) {
    Rule rule;
    rule.id = id;
    rule.sequence = sequence;
    rule.key = Bits128::fromBitString(keyBits);
    rule.mask = Bits128::fromBitString(maskBits);
    rule.priority = priority;
    rule.action = action;
    return rule;
}

// Hand-built scenario that deterministically exercises tuple grouping,
// descending max-priority order and the >= early-stop rule.
void testGroupingOrderAndEarlyStop() {
    std::vector<Rule> rules;
    rules.push_back(makeRule(1, 5, "11110000", "11110000", 101, 1));
    rules.push_back(makeRule(2, 20, "11001100", "11001100", 202, 2));
    rules.push_back(makeRule(3, 10, "00000000", "00000000", 303, 3));
    // Same mask fingerprint as rule 1 -> must join the same tuple; the
    // tuple's current max priority becomes 7.
    rules.push_back(makeRule(4, 7, "11111111", "11110000", 404, 4));

    auto snapshot = TssSnapshot::build(rules, /*version=*/7);
    TSS_CHECK_EQ(snapshot->version(), 7U);
    TSS_CHECK_EQ(snapshot->ruleCount(), 4U);
    TSS_CHECK_EQ(snapshot->tupleCount(), 3U);

    const std::vector<TupleView> views = snapshot->tupleViews();
    TSS_CHECK_EQ(views.size(), 3U);
    // Descending current max priority: 20 (mask 11001100), 10 (zero mask),
    // 7 (mask 11110000).
    TSS_CHECK_EQ(views[0].maxPriority, 20);
    TSS_CHECK(views[0].fingerprint == Bits128::fromBitString("11001100"));
    TSS_CHECK_EQ(views[1].maxPriority, 10);
    TSS_CHECK(views[1].fingerprint == Bits128());
    TSS_CHECK_EQ(views[2].maxPriority, 7);
    TSS_CHECK(views[2].fingerprint == Bits128::fromBitString("11110000"));
    TSS_CHECK_EQ(views[2].ruleCount, 2U);

    // Packet with first four bits 1111: misses the prio-20 tuple bucket,
    // hits the match-all prio-10 rule (id 3), then the next tuple's max is
    // 7 and 10 >= 7 -> immediate early stop. Rules 1/4 never scanned.
    const Bits128 packetLow = Bits128::fromBitString("11110000");
    LookupTrace trace;
    const Rule* winner = snapshot->lookup(packetLow, &trace);
    TSS_CHECK(winner != nullptr);
    TSS_CHECK_EQ(winner->id, 3U);
    TSS_CHECK_EQ(winner->action, 303U);
    TSS_CHECK(trace.earlyStopped);
    TSS_CHECK_EQ(trace.tuplesTotal, 3U);
    TSS_CHECK_EQ(trace.tuplesScanned, 2U);
    TSS_CHECK_EQ(trace.tuplesSkipped, 1U);
    TSS_CHECK_EQ(trace.bestPriority, 10);
    TSS_CHECK_EQ(trace.bestRuleId, 3U);

    // The pruned tuple recorded in the trace is the max-7 tuple and its
    // priority ceiling is not above the achieved best.
    bool foundUnscanned = false;
    for (const TupleScanInfo& info : trace.tuples) {
        if (!info.scanned) {
            foundUnscanned = true;
            TSS_CHECK_EQ(info.maxPriority, 7);
            TSS_CHECK(info.maxPriority <= trace.bestPriority);
        }
    }
    TSS_CHECK(foundUnscanned);

    // Packet exactly matching the prio-20 rule -> highest tuple hits; the
    // scan still prunes the lower-priority tail after the hit.
    const Bits128 packetHigh = Bits128::fromBitString("11001100");
    LookupTrace highTrace;
    const Rule* highWinner = snapshot->lookup(packetHigh, &highTrace);
    TSS_CHECK(highWinner != nullptr);
    TSS_CHECK_EQ(highWinner->id, 2U);
    TSS_CHECK_EQ(highWinner->priority, 20);
    TSS_CHECK(highTrace.earlyStopped);
    TSS_CHECK_EQ(highTrace.tuplesScanned, 1U);

    // Linear oracle agrees on every hand packet.
    TSS_CHECK_EQ(snapshot->lookupLinear(packetLow)->id, 3U);
    TSS_CHECK_EQ(snapshot->lookupLinear(packetHigh)->id, 2U);
}

// Randomized differential testing against two independent linear oracles
// (test-local brute force and the snapshot's own lookupLinear).
void testRandomizedCrossCheck() {
    std::mt19937_64 rng = makeRng(0xC0FFEE1234ULL);
    constexpr size_t kBits = 10;
    constexpr int kTrials = 400;
    constexpr int kPacketsPerTrial = 120;

    for (int trial = 0; trial < kTrials; ++trial) {
        const size_t ruleCount = static_cast<size_t>(rng() % 40U) + 1U;
        std::vector<int> priorities(ruleCount);
        for (size_t i = 0; i < ruleCount; ++i) {
            priorities[i] = static_cast<int>(i);
        }
        std::shuffle(priorities.begin(), priorities.end(), rng);

        std::vector<Rule> rules;
        rules.reserve(ruleCount);
        for (size_t i = 0; i < ruleCount; ++i) {
            Rule rule;
            rule.id = static_cast<uint64_t>(i + 1U);
            rule.sequence = i;
            rule.key = Bits128::fromBitString(randomBitString(rng, kBits, 0.5));
            rule.mask = Bits128::fromBitString(randomBitString(rng, kBits, 0.5));
            rule.priority = priorities[i];
            rule.action = rule.id * 7U;
            rules.push_back(rule);
        }

        auto snapshot = TssSnapshot::build(rules, static_cast<uint64_t>(trial + 1));

        // Tuple order invariant: max priorities non-increasing.
        const std::vector<TupleView> views = snapshot->tupleViews();
        for (size_t i = 1; i < views.size(); ++i) {
            TSS_CHECK_MSG(views[i - 1].maxPriority >= views[i].maxPriority,
                          "tuple priority order violated");
        }

        for (int packetIndex = 0; packetIndex < kPacketsPerTrial; ++packetIndex) {
            const Bits128 packet =
                Bits128::fromBitString(randomBitString(rng, kBits, 0.5));

            const uint64_t oracleId = bruteClassify(rules, packet);
            const Rule* tssWinner = snapshot->lookup(packet);
            const Rule* linearWinner = snapshot->lookupLinear(packet);
            const uint64_t tssId = (tssWinner != nullptr) ? tssWinner->id : 0U;
            const uint64_t linearId = (linearWinner != nullptr) ? linearWinner->id : 0U;

            std::ostringstream detail;
            detail << "trial=" << trial << " packet=" << packet.toBitString(kBits)
                   << " oracle=" << oracleId << " tss=" << tssId
                   << " linear=" << linearId;
            TSS_CHECK_MSG(tssId == oracleId, detail.str());
            TSS_CHECK_MSG(linearId == oracleId, detail.str());

            // Trace/pruning invariant on a traced lookup.
            LookupTrace trace;
            snapshot->lookup(packet, &trace);
            if (trace.earlyStopped) {
                TSS_CHECK(trace.bestPriority >= 0);
                for (const TupleScanInfo& info : trace.tuples) {
                    if (!info.scanned) {
                        TSS_CHECK_MSG(info.maxPriority <= trace.bestPriority,
                                      "early stop skipped a tuple above best priority");
                    }
                }
            }
            TSS_CHECK(trace.tuplesScanned + trace.tuplesSkipped == trace.tuplesTotal ||
                      !trace.earlyStopped);
        }
    }
}

// Larger table smoke + differential check, with a rough throughput print.
void testLargeTableCrossCheck() {
    std::mt19937_64 rng = makeRng(0xBADC0FFEEULL);
    constexpr size_t kBits = 20;
    constexpr size_t kRuleCount = 5000;
    constexpr int kPacketCount = 300;

    std::vector<Rule> rules;
    rules.reserve(kRuleCount);
    for (size_t i = 0; i < kRuleCount; ++i) {
        Rule rule;
        rule.id = i + 1U;
        rule.sequence = i;
        rule.key = Bits128::fromBitString(randomBitString(rng, kBits, 0.5));
        // Sparser masks keep the number of simultaneous matches meaningful.
        rule.mask = Bits128::fromBitString(randomBitString(rng, kBits, 0.28));
        rule.priority = static_cast<int>(i); // globally unique
        rule.action = rule.id;
        rules.push_back(rule);
    }

    auto snapshot = TssSnapshot::build(std::move(rules), 1);
    std::vector<Bits128> packets;
    packets.reserve(kPacketCount);
    for (int i = 0; i < kPacketCount; ++i) {
        packets.push_back(Bits128::fromBitString(randomBitString(rng, kBits, 0.5)));
    }

    const auto start = std::chrono::steady_clock::now();
    for (const Bits128& packet : packets) {
        const Rule* winner = snapshot->lookup(packet);
        const Rule* linear = snapshot->lookupLinear(packet);
        const uint64_t winnerId = (winner != nullptr) ? winner->id : 0U;
        const uint64_t linearId = (linear != nullptr) ? linear->id : 0U;
        TSS_CHECK_EQ(winnerId, linearId);
    }
    const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();
    std::cout << "  large table: rules=" << snapshot->ruleCount()
              << " tuples=" << snapshot->tupleCount()
              << " packets=" << kPacketCount
              << " total=" << elapsedUs << "us"
              << " avg=" << (elapsedUs / static_cast<long long>(kPacketCount))
              << "us/lookup\n";
}

} // namespace

int main() {
    testGroupingOrderAndEarlyStop();
    testRandomizedCrossCheck();
    testLargeTableCrossCheck();
    return finishSuite("tss_crosscheck");
}
