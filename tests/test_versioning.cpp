// Validation suite 4: dynamic rule add/remove and atomic version visibility.
//
// Verifies monotonic publish versions, immutable snapshot pinning across
// later publishes/removes, upsert semantics, auto ids, and a concurrent
// reader/writer stress where every acquired snapshot is internally
// consistent with the linear oracle.

#include "tss_test_util.hpp"

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

using namespace tss;
using namespace tss_test;

namespace {

Rule makeVersionedRule(uint64_t id, int priority, uint64_t action,
                       const std::string& tag = "") {
    Rule rule;
    rule.id = id;
    rule.priority = priority;
    rule.action = action;
    rule.tag = tag;
    rule.key = Bits128::fromBitString("10101010");
    rule.mask = Bits128::fromBitString("11110000");
    return rule;
}

void testPublishVersionsAndSnapshotPinning() {
    TssClassifier classifier;
    TSS_CHECK_EQ(classifier.publishedVersion(), 0U);
    auto empty = classifier.snapshot();
    TSS_CHECK_EQ(empty->ruleCount(), 0U);
    TSS_CHECK_EQ(empty->tupleCount(), 0U);

    TSS_CHECK_EQ(classifier.addRule(makeVersionedRule(1, 10, 100, "a")), 1U);
    TSS_CHECK_EQ(classifier.addRule(makeVersionedRule(2, 20, 200, "b")), 2U);
    TSS_CHECK_EQ(classifier.stagedRuleCount(), 2U);

    const uint64_t v1 = classifier.publish();
    TSS_CHECK_EQ(v1, 1U);
    TSS_CHECK_EQ(classifier.publishedVersion(), 1U);
    auto snap1 = classifier.snapshot();
    TSS_CHECK_EQ(snap1->version(), 1U);
    TSS_CHECK_EQ(snap1->ruleCount(), 2U);
    TSS_CHECK(snap1->ruleById(1) != nullptr);
    TSS_CHECK(snap1->ruleById(2) != nullptr);

    // Packet with first nibble 1010 hits the shared mask bucket; rule 2 has
    // higher priority and wins.
    const Bits128 packet = Bits128::fromBitString("10101111");
    const Rule* winner = snap1->lookup(packet);
    TSS_CHECK(winner != nullptr);
    TSS_CHECK_EQ(winner->id, 2U);
    TSS_CHECK_EQ(winner->action, 200U);

    // Mutate staging and publish v2: add a higher-priority rule and remove
    // rule 1.
    TSS_CHECK_EQ(classifier.addRule(makeVersionedRule(3, 30, 300, "c")), 3U);
    TSS_CHECK(classifier.removeRule(1));
    TSS_CHECK(!classifier.removeRule(999));
    const uint64_t v2 = classifier.publish();
    TSS_CHECK_EQ(v2, 2U);
    auto snap2 = classifier.snapshot();
    TSS_CHECK_EQ(snap2->version(), 2U);
    TSS_CHECK_EQ(snap2->ruleCount(), 2U);
    TSS_CHECK(snap2->ruleById(1) == nullptr);
    TSS_CHECK(snap2->ruleById(2) != nullptr);
    TSS_CHECK(snap2->ruleById(3) != nullptr);

    // The pinned v1 snapshot remains fully usable and unchanged.
    TSS_CHECK_EQ(snap1->ruleCount(), 2U);
    TSS_CHECK(snap1->ruleById(1) != nullptr);
    TSS_CHECK(snap1->ruleById(3) == nullptr);
    TSS_CHECK_EQ(snap1->lookup(packet)->id, 2U);

    // The classifier convenience forwarder sees v2.
    TSS_CHECK_EQ(classifier.lookup(packet)->id, 3U);

    // Upsert by id replaces fields in place and keeps the id.
    Rule updated = makeVersionedRule(2, 5, 250, "b-updated");
    TSS_CHECK_EQ(classifier.addRule(updated), 2U);
    classifier.publish();
    auto snap3 = classifier.snapshot();
    const Rule* updatedRule = snap3->ruleById(2);
    TSS_CHECK(updatedRule != nullptr);
    TSS_CHECK_EQ(updatedRule->priority, 5);
    TSS_CHECK_EQ(updatedRule->action, 250U);
    TSS_CHECK_EQ(updatedRule->tag, "b-updated");
    TSS_CHECK_EQ(snap3->ruleCount(), 2U); // id 2 and id 3 only

    // Tag-based removal and clear.
    TSS_CHECK(classifier.removeRuleByTag("c"));
    TSS_CHECK(!classifier.removeRuleByTag("missing"));
    classifier.publish();
    TSS_CHECK_EQ(classifier.snapshot()->ruleCount(), 1U);
    classifier.clearStagedRules();
    TSS_CHECK_EQ(classifier.stagedRuleCount(), 0U);
    classifier.publish();
    TSS_CHECK_EQ(classifier.snapshot()->ruleCount(), 0U);
}

void testAutoIdsAndExplicitIdCollision() {
    TssClassifier classifier;
    Rule first;
    first.priority = 1;
    TSS_CHECK_EQ(classifier.addRule(first), 1U);
    Rule second;
    second.priority = 2;
    TSS_CHECK_EQ(classifier.addRule(second), 2U);

    Rule explicitFive;
    explicitFive.id = 5;
    explicitFive.priority = 5;
    TSS_CHECK_EQ(classifier.addRule(explicitFive), 5U);

    Rule autoAfterExplicit;
    autoAfterExplicit.priority = 6;
    // Auto id must not collide with the explicit id 5.
    TSS_CHECK_EQ(classifier.addRule(autoAfterExplicit), 6U);

    classifier.publish();
    auto snapshot = classifier.snapshot();
    TSS_CHECK_EQ(snapshot->ruleCount(), 4U);
    TSS_CHECK(snapshot->ruleById(1) != nullptr);
    TSS_CHECK(snapshot->ruleById(2) != nullptr);
    TSS_CHECK(snapshot->ruleById(5) != nullptr);
    TSS_CHECK(snapshot->ruleById(6) != nullptr);
}

void testConcurrentReadersAndPublisher() {
    TssClassifier classifier;
    const Bits128 packet = Bits128::fromBitString("10101010");
    std::atomic<bool> stopReaders{false};
    std::atomic<long long> readerChecks{0};
    std::atomic<int> readerFailures{0};

    auto readerLoop = [&]() {
        std::mt19937_64 rng(
            static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id())));
        while (!stopReaders.load(std::memory_order_relaxed)) {
            auto snapshot = classifier.snapshot();
            const Rule* tssWinner = snapshot->lookup(packet);
            const Rule* linearWinner = snapshot->lookupLinear(packet);
            const uint64_t tssId = (tssWinner != nullptr) ? tssWinner->id : 0U;
            const uint64_t linearId = (linearWinner != nullptr) ? linearWinner->id : 0U;
            if (tssId != linearId) {
                readerFailures.fetch_add(1, std::memory_order_relaxed);
            }
            // Every published snapshot must answer consistently for a second
            // packet too.
            const Bits128 other = Bits128::fromBitString(
                tss_test::randomBitString(rng, 8, 0.5));
            const Rule* a = snapshot->lookup(other);
            const Rule* b = snapshot->lookupLinear(other);
            const uint64_t idA = (a != nullptr) ? a->id : 0U;
            const uint64_t idB = (b != nullptr) ? b->id : 0U;
            if (idA != idB) {
                readerFailures.fetch_add(1, std::memory_order_relaxed);
            }
            readerChecks.fetch_add(2, std::memory_order_relaxed);
        }
    };

    std::thread reader1(readerLoop);
    std::thread reader2(readerLoop);

    constexpr int kWritersRounds = 250;
    for (int i = 0; i < kWritersRounds; ++i) {
        Rule rule = makeVersionedRule(static_cast<uint64_t>(1000 + i),
                                      1000 + i, static_cast<uint64_t>(i));
        classifier.addRule(rule);
        if (i >= 20 && (i % 7 == 0)) {
            classifier.removeRule(static_cast<uint64_t>(1000 + i - 20));
        }
        classifier.publish();
    }

    stopReaders.store(true, std::memory_order_release);
    reader1.join();
    reader2.join();

    std::cout << "  concurrent reader checks=" << readerChecks.load()
              << " failures=" << readerFailures.load() << '\n';
    TSS_CHECK_EQ(readerFailures.load(), 0);
    TSS_CHECK(readerChecks.load() > 0);

    // Final published state is coherent against the linear oracle on a
    // batch of packets.
    auto finalSnapshot = classifier.snapshot();
    std::mt19937_64 rng(0xCAFEBABEULL);
    for (int i = 0; i < 500; ++i) {
        const Bits128 candidate =
            Bits128::fromBitString(tss_test::randomBitString(rng, 8, 0.5));
        const Rule* tssWinner = finalSnapshot->lookup(candidate);
        const Rule* linearWinner = finalSnapshot->lookupLinear(candidate);
        const uint64_t tssId = (tssWinner != nullptr) ? tssWinner->id : 0U;
        const uint64_t linearId = (linearWinner != nullptr) ? linearWinner->id : 0U;
        TSS_CHECK_EQ(tssId, linearId);
    }
}

} // namespace

int main() {
    testPublishVersionsAndSnapshotPinning();
    testAutoIdsAndExplicitIdCollision();
    testConcurrentReadersAndPublisher();
    return finishSuite("tss_versioning");
}
