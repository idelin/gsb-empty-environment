#include "minitest.hpp"
#include "test_util.hpp"

#include <memory>
#include <string>

using namespace tailer;
using namespace testutil;

namespace {

CheckpointKey makeKey(std::uint64_t inode, const std::string& head) {
    Fingerprint fp = fingerprintBytes(head.data(), head.size());
    return CheckpointKey{inode, fp};
}

}  // namespace

TEST(AckOutOfOrderMergesToContiguousHighWater) {
    TempDir dir("tailer-ack");
    const std::string ckptPath = dir.str() + "/checkpoints.dat";
    CheckpointStore store(ckptPath);
    AckManager ack(store);

    const CheckpointKey key = makeKey(1001, "generation-head-A");
    BatchId b1 = ack.registerBatch(key, 100, {1, 2});
    BatchId b2 = ack.registerBatch(key, 250, {3, 4});
    BatchId b3 = ack.registerBatch(key, 400, {5, 6});

    // Ack the tail first: nothing contiguous may advance.
    ack.ackBatch(b3);
    CHECK_EQ(ack.committedOffset(key), 0U);
    CHECK(!store.get(key).has_value());
    CHECK_EQ(ack.pendingBatchCount(), 3U);

    // Middle ack still blocked by the unacked head batch.
    ack.ackBatch(b2);
    CHECK_EQ(ack.committedOffset(key), 0U);
    CHECK(!store.get(key).has_value());

    // Head ack closes the gap and merges the already-acked later batches.
    ack.ackBatch(b1);
    CHECK_EQ(ack.committedOffset(key), 400U);
    CHECK(store.get(key).has_value());
    CHECK_EQ(*store.get(key), 400U);
    CHECK_EQ(ack.pendingBatchCount(), 0U);

    // Persisted file survives a reload.
    CheckpointStore reloaded(ckptPath);
    CHECK_EQ(*reloaded.get(key), 400U);
}

TEST(AckIncrementalContiguousAdvance) {
    TempDir dir("tailer-ack2");
    CheckpointStore store(dir.str() + "/ck.dat");
    AckManager ack(store);
    const CheckpointKey key = makeKey(2002, "head-B");

    BatchId b1 = ack.registerBatch(key, 100);
    BatchId b2 = ack.registerBatch(key, 200);
    BatchId b3 = ack.registerBatch(key, 300);

    ack.ackBatch(b1);
    CHECK_EQ(ack.committedOffset(key), 100U);
    CHECK_EQ(*store.get(key), 100U);

    ack.ackBatch(b3);  // gap at b2
    CHECK_EQ(ack.committedOffset(key), 100U);
    CHECK_EQ(*store.get(key), 100U);

    ack.ackBatch(b2);  // gap closes -> merge to 300
    CHECK_EQ(ack.committedOffset(key), 300U);
    CHECK_EQ(*store.get(key), 300U);
}

TEST(AckEventLevelCompletion) {
    TempDir dir("tailer-ack3");
    CheckpointStore store(dir.str() + "/ck.dat");
    AckManager ack(store);
    const CheckpointKey key = makeKey(3003, "head-C");

    BatchId batch = ack.registerBatch(key, 512, {101, 102, 103});
    CHECK(!ack.ackEvent(101));
    CHECK_EQ(ack.committedOffset(key), 0U);
    CHECK(!ack.ackEvent(102));
    CHECK(ack.ackEvent(103));  // last event completes the batch
    CHECK_EQ(ack.committedOffset(key), 512U);
    CHECK_EQ(*store.get(key), 512U);

    // Unknown ids/sequences are safe no-ops.
    ack.ackBatch(99999);
    CHECK(!ack.ackEvent(99999));
    CHECK_EQ(ack.pendingBatchCount(), 0U);
    (void)batch;
}

TEST(AckPerKeyIndependentWatermarks) {
    TempDir dir("tailer-ack4");
    CheckpointStore store(dir.str() + "/ck.dat");
    AckManager ack(store);
    const CheckpointKey k1 = makeKey(1, "same-inode-head-one");
    const CheckpointKey k2 = makeKey(2, "other-inode-head");

    BatchId a1 = ack.registerBatch(k1, 10);
    BatchId a2 = ack.registerBatch(k1, 20);
    BatchId b1 = ack.registerBatch(k2, 100);

    ack.ackBatch(a2);  // k1 head a1 missing -> no advance
    CHECK_EQ(ack.committedOffset(k1), 0U);
    ack.ackBatch(b1);
    CHECK_EQ(ack.committedOffset(k2), 100U);
    CHECK_EQ(*store.get(k2), 100U);

    ack.ackBatch(a1);  // k1 merges to 20; k2 unaffected
    CHECK_EQ(ack.committedOffset(k1), 20U);
    CHECK_EQ(*store.get(k1), 20U);
    CHECK_EQ(*store.get(k2), 100U);

    // Checkpoint file contains both keys.
    const std::string content = readFile(dir.str() + "/ck.dat");
    CHECK(content.find("CKP1") != std::string::npos);
    CheckpointStore reloaded(dir.str() + "/ck.dat");
    CHECK_EQ(*reloaded.get(k1), 20U);
    CHECK_EQ(*reloaded.get(k2), 100U);
}

TEST(CheckpointStoreAtomicFormatRoundTrip) {
    TempDir dir("tailer-ck");
    const std::string path = dir.str() + "/nested/state/checkpoints.dat";
    ensureDirectory(dir.str() + "/nested/state");
    {
        CheckpointStore store(path);
        const CheckpointKey key = makeKey(4242, "format-head");
        store.save(key, 9876543210ULL);
    }
    {
        CheckpointStore store(path);
        const CheckpointKey key = makeKey(4242, "format-head");
        CHECK(store.get(key).has_value());
        CHECK_EQ(*store.get(key), 9876543210ULL);
    }
}
