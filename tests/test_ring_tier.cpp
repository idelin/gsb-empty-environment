#include "minitest.hpp"
#include "test_util.hpp"

#include <memory>
#include <vector>

using namespace tailer;
using namespace testutil;

namespace {

Batch makeBatch(BatchId id, const std::string& payload) {
    Batch batch;
    batch.id = id;
    batch.source = CheckpointKey{1, Fingerprint{1, 2}};
    batch.endOffset = id * 10;
    LogEvent event;
    event.seq = id;
    event.source = batch.source;
    event.text = payload;
    event.endOffset = id * 10;
    batch.events.push_back(std::move(event));
    return batch;
}

}  // namespace

TEST(TieredRingSpillsToSimulatedDiskAndPreservesOrder) {
    const std::size_t memCapacity = 2;
    const std::size_t diskSlots = 8;
    const std::size_t slotBytes = 256;
    auto disk = std::make_shared<MemoryDiskStore>(
        detail::kDiskRingHeaderBytes + diskSlots * slotBytes);

    TieredOutputRing ring(memCapacity, disk, diskSlots, slotBytes);

    for (BatchId id = 0; id < 10; ++id) {
        CHECK(ring.push(makeBatch(id, "payload-" + std::to_string(id))));
    }
    CHECK_EQ(ring.memorySize(), 2U);
    CHECK_EQ(ring.diskSize(), 8U);
    CHECK_EQ(ring.size(), 10U);
    CHECK(ring.diskActive());
    CHECK_EQ(ring.spillCount(), 8U);

    std::vector<BatchId> order;
    Batch out;
    while (ring.pop(out)) order.push_back(out.id);
    CHECK((order == std::vector<BatchId>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
    CHECK(ring.empty());
    CHECK(!ring.diskActive());  // tier mode reset after disk drained

    // After draining, new batches use the memory tier again.
    CHECK(ring.push(makeBatch(100, "after-drain")));
    CHECK_EQ(ring.memorySize(), 1U);
    CHECK_EQ(ring.diskSize(), 0U);
    CHECK(ring.pop(out));
    CHECK_EQ(out.id, 100U);
}

TEST(TieredRingBackpressureRetryDoesNotLoseBatch) {
    const std::size_t diskSlots = 2;
    const std::size_t slotBytes = 128;
    auto disk = std::make_shared<MemoryDiskStore>(
        detail::kDiskRingHeaderBytes + diskSlots * slotBytes);
    TieredOutputRing ring(1, disk, diskSlots, slotBytes);

    CHECK(ring.push(makeBatch(0, "b0")));   // memory
    CHECK(ring.push(makeBatch(1, "b1")));   // spill disk slot 0
    CHECK(ring.push(makeBatch(2, "b2")));   // spill disk slot 1
    Batch stuck = makeBatch(3, "b3");
    CHECK(!ring.push(stuck));                // both tiers full -> backpressure

    Batch out;
    CHECK(ring.pop(out));
    CHECK_EQ(out.id, 0U);  // memory oldest first
    CHECK(ring.pop(out));
    CHECK_EQ(out.id, 1U);  // then disk records in order

    // A disk slot freed; retrying the rejected batch succeeds.
    CHECK(ring.push(stuck));
    CHECK(ring.pop(out));
    CHECK_EQ(out.id, 2U);
    CHECK(ring.pop(out));
    CHECK_EQ(out.id, 3U);
    CHECK(ring.empty());
}

TEST(TailerOverSimulatedDiskSpillsAndDeliversInOrder) {
    TempDir dir("tailer-tier-sim");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    const std::size_t diskSlots = 16;
    const std::size_t slotBytes = 1024;
    auto simulatedDisk = std::make_shared<MemoryDiskStore>(
        detail::kDiskRingHeaderBytes + diskSlots * slotBytes);

    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 5;
    cfg.memoryRingCapacity = 1;  // force immediate spill
    cfg.batchMaxEvents = 1;      // one batch per record
    cfg.diskSlotCount = diskSlots;
    cfg.diskSlotBytes = slotBytes;
    cfg.parser = stackParserConfig(1u << 20, 600000);

    std::string content;
    for (int i = 0; i < 12; ++i) content += tokenLine(7000 + i, "sim-disk");
    writeFile(logPath, content);

    ManualTimeSource clock;
    Tailer tailer(cfg, clock, simulatedDisk);

    auto batches = cycle(tailer);
    CHECK_EQ(batches.size(), 12U);
    std::vector<int> ids = extractTokens(eventTexts(batches));
    std::vector<int> expected;
    for (int i = 0; i < 12; ++i) expected.push_back(7000 + i);
    CHECK(ids == expected);
    CHECK(tailer.outputRing().spillCount() > 0U);

    // All batches are ackable and advance the checkpoint.
    for (const Batch& batch : batches) tailer.ackBatch(batch.id);
    const CheckpointKey key = tailer.currentKey();
    CHECK_EQ(tailer.checkpointStore().getOrZero(key), content.size());
}
