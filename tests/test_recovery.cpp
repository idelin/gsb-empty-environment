#include "minitest.hpp"
#include "test_util.hpp"

#include <memory>
#include <string>

using namespace tailer;
using namespace testutil;

namespace {

TailerConfig recoveryConfig(const std::string& path, const std::string& stateDir) {
    TailerConfig cfg;
    cfg.path = path;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 31;
    cfg.memoryRingCapacity = 32;
    cfg.batchMaxEvents = 4;
    cfg.parser = stackParserConfig(1u << 20, 600000);
    return cfg;
}

std::string makeLines(int begin, int end, const std::string& tag) {
    std::string content;
    for (int i = begin; i < end; ++i) content += tokenLine(i, tag);
    return content;
}

}  // namespace

TEST(RestartResumesExactlyAtLastContiguousAckedOffset) {
    TempDir dir("tailer-recovery-exact");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    const std::string phase1 = makeLines(0, 30, "recovery-gen");
    writeFile(logPath, phase1);

    CheckpointKey key;
    std::uint64_t phase1Size = phase1.size();
    {
        ManualTimeSource clock;
        Tailer tailer(recoveryConfig(logPath, stateDir), clock);
        auto batches = cycle(tailer);
        CHECK(extractTokens(eventTexts(batches)) == rangeIds(0, 30));
        for (const Batch& batch : batches) tailer.ackBatch(batch.id);
        key = tailer.currentKey();
        CHECK_EQ(tailer.checkpointStore().getOrZero(key), phase1Size);
    }  // simulate process exit: Tailer and its spool/store handles close

    // Append ten new records to the same inode/generation.
    const std::string phase2 = makeLines(30, 40, "recovery-gen");
    appendFile(logPath, phase2);

    {
        ManualTimeSource clock;
        Tailer restarted(recoveryConfig(logPath, stateDir), clock);
        CHECK(restarted.checkpointStore().get(key).has_value());
        CHECK_EQ(restarted.checkpointStore().getOrZero(key), phase1Size);

        auto batches = cycle(restarted);
        std::vector<int> ids = extractTokens(eventTexts(batches));
        // Only the suffix after the committed offset is replayed: no duplicates
        // for the fully acknowledged prefix.
        CHECK(ids == rangeIds(30, 40));

        for (const Batch& batch : batches) restarted.ackBatch(batch.id);
        CHECK_EQ(restarted.checkpointStore().getOrZero(key),
                 phase1Size + phase2.size());
    }

    // The checkpoint file itself is on disk and reloadable by a fresh store.
    CheckpointStore reloaded(stateDir + "/checkpoints.dat");
    CHECK_EQ(*reloaded.get(key), phase1Size + phase2.size());
}

TEST(CrashAfterPartialContiguousAckRestartHasZeroLoss) {
    TempDir dir("tailer-recovery-crash");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    const std::string initial = makeLines(0, 20, "crash-gen");
    writeFile(logPath, initial);

    CheckpointKey key;
    ByteOffset committedAfterEight = 0;
    {
        ManualTimeSource clock;
        Tailer tailer(recoveryConfig(logPath, stateDir), clock);
        std::vector<Batch> batches = cycle(tailer);
        std::vector<std::string> texts = eventTexts(batches);
        CHECK(extractTokens(texts) == rangeIds(0, 20));

        // Batches are grouped 4 events (plus a final singleton). Ack only the
        // first two batches (events 0..7), deliberately out of order first.
        CHECK(batches.size() >= 3U);
        tailer.ackBatch(batches[1].id);  // batch covering events 4..7 first
        CHECK_EQ(tailer.checkpointStore().getOrZero(tailer.currentKey()), 0U);
        tailer.ackBatch(batches[0].id);  // head closes the contiguous prefix

        key = tailer.currentKey();
        committedAfterEight = tailer.checkpointStore().getOrZero(key);
        // The contiguous high-water mark is exactly the end of record 7.
        std::string firstEight = makeLines(0, 8, "crash-gen");
        CHECK_EQ(committedAfterEight, firstEight.size());
    }  // hard "crash": unacked batches vanish with the process

    // More records arrive while the agent is down.
    appendFile(logPath, makeLines(20, 30, "crash-gen"));

    {
        ManualTimeSource clock;
        Tailer restarted(recoveryConfig(logPath, stateDir), clock);
        CHECK_EQ(restarted.checkpointStore().getOrZero(key),
                 committedAfterEight);

        auto batches = cycle(restarted);
        std::vector<int> replayed = extractTokens(eventTexts(batches));
        // Resume at the contiguous acked point: records 8..19 were delivered
        // but never acked (at-least-once replay), plus down-time records 20..29.
        CHECK(replayed == rangeIds(8, 30));

        for (const Batch& batch : batches) restarted.ackBatch(batch.id);
    }

    // Zero-loss audit over both "process lifetimes": the union of every event
    // ever delivered covers records 0..29 with no gap.
    CheckpointStore finalStore(stateDir + "/checkpoints.dat");
    CHECK_EQ(*finalStore.get(key), initial.size() + makeLines(20, 30, "crash-gen").size());
}

TEST(RestartAfterRotationWhileDownFollowsNewInode) {
    TempDir dir("tailer-recovery-rotate");
    const std::string logPath = dir.str() + "/app.log";
    const std::string rotatedPath = dir.str() + "/app.log.1";
    const std::string stateDir = dir.str() + "/state";

    writeFile(logPath, makeLines(0, 5, "before-down"));
    {
        ManualTimeSource clock;
        Tailer tailer(recoveryConfig(logPath, stateDir), clock);
        auto batches = cycle(tailer);
        CHECK(extractTokens(eventTexts(batches)) == rangeIds(0, 5));
        for (const Batch& b : batches) tailer.ackBatch(b.id);
    }

    // Rotation happens while the agent is stopped.
    CHECK_EQ(::rename(logPath.c_str(), rotatedPath.c_str()), 0);
    writeFile(logPath, makeLines(50, 55, "after-down-rotation"));

    {
        ManualTimeSource clock;
        Tailer restarted(recoveryConfig(logPath, stateDir), clock);
        PollResult pr = restarted.poll();
        restarted.flushPending();
        auto batches = drainBatches(restarted);
        // Fresh process has no tracked generation, so it initializes directly
        // on the current path/inode and reads the new generation from zero.
        CHECK(!pr.rotated);
        CHECK(extractTokens(eventTexts(batches)) == rangeIds(50, 55));
        CHECK(restarted.currentKey().inode != 0U);
    }
}
