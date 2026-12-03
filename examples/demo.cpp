// tss_demo — end-to-end walkthrough of the TSS classifier and safe megaflow
// derivation. Exits 0 when all built-in invariants hold, non-zero otherwise.

#include <tss/tss.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace tss;

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& message) {
    std::cout << (condition ? "  [PASS] " : "  [FAIL] ") << message << '\n';
    if (!condition) {
        ++g_failures;
    }
}

std::string ip(uint32_t value) {
    return std::to_string((value >> 24) & 0xFFU) + "." +
           std::to_string((value >> 16) & 0xFFU) + "." +
           std::to_string((value >> 8) & 0xFFU) + "." +
           std::to_string(value & 0xFFU);
}

void printTupleTable(const TssSnapshot& snapshot) {
    std::cout << "  Tuples (scan order):\n";
    const std::vector<TupleView> views = snapshot.tupleViews();
    for (size_t i = 0; i < views.size(); ++i) {
        std::cout << "    #" << i << " maxPriority=" << views[i].maxPriority
                  << " rules=" << views[i].ruleCount
                  << " fingerprint=0x" << views[i].fingerprint.toHex() << '\n';
    }
}

} // namespace

int main() {
    std::cout << "=== TSS multi-mask classifier + safe Megaflow demo ===\n\n";

    // ---- Scenario: high-priority precise DROP vs broad low ALLOW --------
    Rule highDrop;
    highDrop.id = 1;
    highDrop.sequence = 1;
    highDrop.priority = 100;
    highDrop.action = 1;
    highDrop.tag = "DROP 10.0.0.1 -> 8.8.8.8:80/tcp";
    highDrop.key = encodeFiveTuple(FiveTuple{0x0A000001U, 0x08080808U, 6, 1234, 80});
    highDrop.mask = encodeFiveTupleMask(FiveTupleMask{});

    Rule lowAllow;
    lowAllow.id = 2;
    lowAllow.sequence = 2;
    lowAllow.priority = 10;
    lowAllow.action = 0;
    lowAllow.tag = "ALLOW all";
    lowAllow.key = encodeFiveTuple(FiveTuple{});
    lowAllow.mask = encodeFiveTupleMask(FiveTupleMask{0U, 0U, 0U, 0U, 0U});

    // A third, lower-priority tuple: a dst-port-only rule (prio 5) that the
    // packet does match, but which is pruned by the early-stop rule once the
    // prio-10 match-all winner is known (10 >= 5).
    Rule lowPortRule;
    lowPortRule.id = 3;
    lowPortRule.sequence = 3;
    lowPortRule.priority = 5;
    lowPortRule.action = 2;
    lowPortRule.tag = "ALLOW dst-port 80 (prio 5, pruned)";
    lowPortRule.key = encodeFiveTuple(FiveTuple{0U, 0U, 0U, 0U, 80});
    lowPortRule.mask = encodeFiveTupleMask(FiveTupleMask{0U, 0U, 0U, 0U, 0xFFFFU});

    TssClassifier classifier;
    classifier.addRule(highDrop);
    classifier.addRule(lowAllow);
    classifier.addRule(lowPortRule);
    classifier.publish();
    auto snapshot = classifier.snapshot();

    std::cout << "[1] Rule table grouped by mask fingerprint\n";
    printTupleTable(*snapshot);

    const FiveTuple packetFive{0x0A000002U, 0x08080808U, 6, 1234, 80};
    const Bits128 packet = encodeFiveTuple(packetFive);
    std::cout << "\n[2] Lookup packet src=" << ip(packetFive.srcIp)
              << " dst=" << ip(packetFive.dstIp)
              << " proto=" << static_cast<unsigned>(packetFive.proto)
              << " sport=" << packetFive.srcPort << " dport=" << packetFive.dstPort << '\n';

    LookupTrace trace;
    const Rule* winner = snapshot->lookup(packet, &trace);
    if (winner != nullptr) {
        std::cout << "  winner: id=" << winner->id << " priority=" << winner->priority
                  << " action=" << winner->action << " (" << winner->tag << ")\n";
    }
    std::cout << "  scan: tuplesTotal=" << trace.tuplesTotal
              << " scanned=" << trace.tuplesScanned
              << " skipped=" << trace.tuplesSkipped
              << " earlyStopped=" << (trace.earlyStopped ? "yes" : "no") << '\n';
    for (const TupleScanInfo& info : trace.tuples) {
        std::cout << "    tuple fp=0x" << info.fingerprint.toHex().substr(0, 16)
                  << " maxPrio=" << info.maxPriority
                  << " scanned=" << (info.scanned ? "y" : "n")
                  << " hit=" << (info.hit ? ("id=" + std::to_string(info.hitRuleId)) : "no")
                  << '\n';
    }
    expect(winner != nullptr && winner->id == 2,
           "packet classifies to prio-10 ALLOW rule (not the pruned prio-5 rule)");
    expect(trace.earlyStopped && trace.tuplesSkipped == 1U,
           "early-stop prunes the remaining max-priority-5 tuple");

    std::cout << "\n[3] Safe Megaflow mask derivation with staged trail\n";
    MegaflowResult mega = snapshot->deriveMegaflow(packet, MegaflowOptions{true, 20});
    std::cout << "  winner mask popcount=" << mega.winnerMask.popcount() << '\n';
    std::cout << "  staged trie levels:\n";
    for (const StagedLevel& level : mega.levels) {
        std::cout << "    level " << level.level << " staged bit 0x"
                  << level.stagedMask.toHex() << " pruned rules:";
        for (uint64_t id : level.prunedRuleIds) {
            std::cout << ' ' << id;
        }
        std::cout << '\n';
    }
    for (const StageRecord& stage : mega.stages) {
        std::cout << "  blocker id=" << stage.ruleId << " prio=" << stage.priority
                  << " discriminating bits=" << stage.discriminating.toBitString(104)
                  << " firstDiffLevel=" << stage.firstDiffLevel
                  << " stagedBit=" << stage.stagedBit.toBitString(104) << '\n';
    }
    std::cout << "  raw staged mask popcount=" << mega.stagedMask.popcount()
              << " -> final minimal mask popcount=" << mega.mask.popcount()
              << " exactMinimum=" << (mega.exactMinimum ? "yes" : "no")
              << " proven=" << (mega.safetyProven ? "yes" : "no") << '\n';
    std::cout << "  final mask (first 104 bits): " << mega.mask.toBitString(104) << '\n';

    MegaflowVerification verification = snapshot->verifyMegaflow(mega);
    expect(verification.safe, "final mega mask satisfies the safety proof");
    expect(verification.inclusionMinimal, "final mega mask is inclusion-minimal");
    expect(mega.mask.popcount() == 1, "exact optimum retains a single discriminator bit");

    const Bits128 highPacket =
        encodeFiveTuple(FiveTuple{0x0A000001U, 0x08080808U, 6, 1234, 80});
    const bool highOutsideRegion = !inMegaflowRegion(packet, mega.mask, highPacket);
    expect(highOutsideRegion, "high-priority DROP packet is excluded from the mega region");

    const Bits128 naiveMask = mega.winnerMask;
    expect(inMegaflowRegion(packet, naiveMask, highPacket),
           "naive winner-mask-only cache would admit the DROP packet (vulnerability)");

    std::cout << "\n[4] Versioned visibility check\n";
    Rule extra;
    extra.priority = 0;
    classifier.addRule(extra); // id 0 -> auto-assigned id 4
    const uint64_t v = classifier.publish();
    auto newer = classifier.snapshot();
    std::cout << "  published version=" << v << " rules=" << newer->ruleCount()
              << " (previous snapshot still pinned with " << snapshot->ruleCount()
              << " rules)\n";
    expect(snapshot->ruleCount() == 3 && newer->ruleCount() == 4,
           "old and new snapshots coexist via atomic version switch");

    std::cout << "\nDemo " << (g_failures == 0 ? "completed successfully" : "FAILED")
              << " with " << g_failures << " assertion failure(s).\n";
    return g_failures == 0 ? 0 : 1;
}
