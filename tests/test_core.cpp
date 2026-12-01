#include "minitest.hpp"
#include "test_util.hpp"

#include <cstdint>
#include <string>

using namespace tailer;
using namespace testutil;

TEST(FingerprintStableAndDistinct) {
    const std::string a = "2026-12-02 head bytes\nline two\n";
    const std::string b = "2026-12-03 different head\n";
    Fingerprint fa = fingerprintBytes(a.data(), a.size());
    Fingerprint fa2 = fingerprintBytes(a.data(), a.size());
    Fingerprint fb = fingerprintBytes(b.data(), b.size());
    CHECK(fa == fa2);
    CHECK(fa != fb);
    CHECK_EQ(fa.toHex().size(), 32U);
    CHECK(Fingerprint::fromHex(fa.toHex()) == fa);
    CHECK(Fingerprint::fromHex("00000000000000000000000000000000") == Fingerprint{});

    // Only the first 256 bytes define the fingerprint identity.
    std::string long1(300, 'x');
    std::string long2(256, 'x');
    long2 += std::string(44, 'y');
    Fingerprint fp1 = fingerprintBytes(long1.data(), kFingerprintHeadBytes);
    Fingerprint fp2 = fingerprintBytes(long2.data(), kFingerprintHeadBytes);
    CHECK(fp1 == fp2);
}

TEST(GenerationDecisionTable) {
    Fingerprint fpA = fingerprintBytes("head-A", 6);
    Fingerprint fpB = fingerprintBytes("head-B", 6);

    TrackedGeneration none{};
    FileObservation missing{false, 0, 0, {}, ""};
    CHECK(decideGeneration(none, missing) == GenAction::Absent);

    FileObservation present{true, 100, 10, fpA, ""};
    CHECK(decideGeneration(none, present) == GenAction::Initialize);

    // Empty headSample exercises the hash-only fallback comparison.
    TrackedGeneration tracked{true, 100, fpA, 500, ""};
    // Same inode, size grew, fingerprint stable -> continue.
    FileObservation grow{true, 100, 600, fpA, ""};
    CHECK(decideGeneration(tracked, grow) == GenAction::Continue);

    // Rename/create rotation: new inode wins over everything else.
    FileObservation rotated{true, 200, 10, fpB, ""};
    CHECK(decideGeneration(tracked, rotated) == GenAction::Rotate);

    // CopyTruncate signal 1: size below read offset.
    FileObservation shrunk{true, 100, 100, fpA, ""};
    CHECK(decideGeneration(tracked, shrunk) == GenAction::Truncate);

    // CopyTruncate signal 2: head fingerprint changed while size stays large.
    FileObservation rewritten{true, 100, 900, fpB, ""};
    CHECK(decideGeneration(tracked, rewritten) == GenAction::Truncate);

    // Both signals together.
    FileObservation both{true, 100, 0, fpB, ""};
    CHECK(decideGeneration(tracked, both) == GenAction::Truncate);
}

TEST(HeadPrefixStableUnderAppendGrowth) {
    const std::string originalHead = "short-head-sample";
    Fingerprint fpOld = fingerprintBytes(originalHead.data(), originalHead.size());
    TrackedGeneration tracked{true, 100, fpOld, 146, originalHead};

    // File initially shorter than 256 grows past the fingerprint window: the
    // hash of the first 256 bytes changes, but the original head stays a
    // prefix of the current head -> ordinary append growth, not truncation.
    std::string grownHead = originalHead + std::string(220, 'x');
    Fingerprint fpGrown = fingerprintBytes(grownHead.data(), grownHead.size());
    FileObservation grown{true, 100, 400, fpGrown, grownHead};
    CHECK(decideGeneration(tracked, grown) == GenAction::Continue);

    // Rewritten head no longer starts with the captured sample -> truncation.
    const std::string rewrittenHead = "completely-new-content-at-head!!";
    Fingerprint fpNew = fingerprintBytes(rewrittenHead.data(), rewrittenHead.size());
    FileObservation rewritten{true, 100, 500, fpNew, rewrittenHead};
    CHECK(decideGeneration(tracked, rewritten) == GenAction::Truncate);

    // Truncated to empty: current head cannot contain the sample.
    FileObservation emptied{true, 100, 0, Fingerprint{}, std::string{}};
    CHECK(decideGeneration(tracked, emptied) == GenAction::Truncate);

    // Different inode still takes precedence (rotation).
    FileObservation rotated{true, 999, 10, fpNew, rewrittenHead};
    CHECK(decideGeneration(tracked, rotated) == GenAction::Rotate);
}

TEST(MemoryRingFifoAndWrap) {
    RingBuffer<int> ring(4);
    CHECK(ring.empty());
    for (int i = 1; i <= 4; ++i) CHECK(ring.push(i));
    CHECK(ring.full());
    CHECK(!ring.push(5));  // full -> no drop
    CHECK_EQ(ring.size(), 4U);

    int out = 0;
    CHECK(ring.pop(out));
    CHECK_EQ(out, 1);
    CHECK(ring.push(5));   // reuse freed slot (wrap)
    CHECK_EQ(ring.at(0), 2);
    CHECK_EQ(ring.at(3), 5);

    std::vector<int> drained;
    while (ring.pop(out)) drained.push_back(out);
    CHECK((drained == std::vector<int>{2, 3, 4, 5}));
    CHECK(ring.empty());
    CHECK(!ring.pop(out));
}

TEST(DiskRingSimulatedWrapAndReopen) {
    const std::size_t slots = 5;
    const std::size_t slotBytes = 64;
    const std::uint64_t storeBytes =
        detail::kDiskRingHeaderBytes + slots * slotBytes;
    auto store = std::make_shared<MemoryDiskStore>(storeBytes);

    {
        DiskRingBuffer ring(store, slots, slotBytes);
        CHECK_EQ(ring.capacity(), 5U);
        for (int i = 0; i < 5; ++i) {
            CHECK(ring.push("record-" + std::to_string(i)));
        }
        // Full ring rejects further pushes instead of overwriting.
        CHECK(!ring.push("record-5"));
        CHECK_EQ(ring.size(), 5U);
        std::string got;
        CHECK(ring.pop(got));
        CHECK_STR_EQ(got, "record-0");
        // Free one slot; push wraps around.
        CHECK(ring.push("record-12"));
        CHECK_EQ(ring.size(), 5U);
        std::vector<std::string> all;
        while (ring.pop(got)) all.push_back(got);
        CHECK((all == std::vector<std::string>{
                   "record-1", "record-2", "record-3", "record-4", "record-12"}));
    }

    // Reopen the same simulated disk: header recovered an empty ring.
    {
        DiskRingBuffer reopened(store, slots, slotBytes);
        CHECK(reopened.empty());
        CHECK(reopened.push("after-reopen"));
        std::string got;
        CHECK(reopened.pop(got));
        CHECK_STR_EQ(got, "after-reopen");
    }

    // Persist some records and reopen WITHOUT draining: they must survive.
    {
        DiskRingBuffer ring(store, slots, slotBytes);
        CHECK(ring.push("persisted-A"));
        CHECK(ring.push("persisted-B"));
    }
    {
        DiskRingBuffer reopened(store, slots, slotBytes);
        CHECK_EQ(reopened.size(), 2U);
        std::string a;
        std::string b;
        CHECK(reopened.pop(a));
        CHECK(reopened.pop(b));
        CHECK_STR_EQ(a, "persisted-A");
        CHECK_STR_EQ(b, "persisted-B");
    }
}

TEST(DiskRingRealFileReopen) {
    TempDir dir("tailer-diskring");
    const std::string path = dir.str() + "/ring.dat";
    const std::size_t slots = 4;
    const std::size_t slotBytes = 128;
    const std::uint64_t storeBytes =
        detail::kDiskRingHeaderBytes + slots * slotBytes;

    {
        auto store = std::make_shared<FileDiskStore>(path, storeBytes);
        DiskRingBuffer ring(store, slots, slotBytes);
        CHECK(ring.push("file-record-1"));
        CHECK(ring.push("file-record-2"));
    }  // store closed (fsync + close in dtor)

    {
        auto store = std::make_shared<FileDiskStore>(path, storeBytes);
        DiskRingBuffer ring(store, slots, slotBytes);
        CHECK_EQ(ring.size(), 2U);
        std::string got;
        CHECK(ring.pop(got));
        CHECK_STR_EQ(got, "file-record-1");
        CHECK(ring.pop(got));
        CHECK_STR_EQ(got, "file-record-2");
    }
}

TEST(BatchCodecRoundTrip) {
    Batch batch;
    batch.id = 42;
    batch.source = CheckpointKey{777, Fingerprint{0x1111111111111111ULL,
                                                 0x2222222222222222ULL}};
    batch.endOffset = 12345;
    LogEvent e1;
    e1.seq = 1;
    e1.source = batch.source;
    e1.startOffset = 0;
    e1.endOffset = 100;
    e1.lineCount = 3;
    e1.text = "line1\n    at frame\nCaused by: x";
    LogEvent e2;
    e2.seq = 2;
    e2.source = batch.source;
    e2.startOffset = 100;
    e2.endOffset = 200;
    e2.lineCount = 1;
    e2.truncated = true;
    e2.text = "x";
    batch.events.push_back(e1);
    batch.events.push_back(e2);

    std::string encoded = encodeBatch(batch);
    Batch decoded;
    CHECK(decodeBatch(encoded, decoded));
    CHECK_EQ(decoded.id, 42U);
    CHECK_EQ(decoded.source.inode, 777U);
    CHECK(decoded.source.fp == batch.source.fp);
    CHECK_EQ(decoded.endOffset, 12345U);
    CHECK_EQ(decoded.events.size(), 2U);
    CHECK_STR_EQ(decoded.events[0].text, e1.text);
    CHECK_EQ(decoded.events[0].lineCount, 3U);
    CHECK(!decoded.events[0].truncated);
    CHECK(decoded.events[1].truncated);
    CHECK_STR_EQ(decoded.events[1].text, "x");

    CHECK(!decodeBatch("not a batch", decoded));
}
