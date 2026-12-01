#include "minitest.hpp"
#include "test_util.hpp"

#include <unistd.h>

using namespace tailer;
using namespace testutil;

TEST(RotationRenameCreateDrainsOldHandleTailFirst) {
    TempDir dir("tailer-rotation");
    const std::string logPath = dir.str() + "/app.log";
    const std::string rotatedPath = dir.str() + "/app.log.1";
    const std::string stateDir = dir.str() + "/state";

    ManualTimeSource clock;
    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 13;
    cfg.memoryRingCapacity = 16;
    cfg.batchMaxEvents = 2;
    cfg.parser = stackParserConfig(1u << 20, 600000);

    // Generation 0: six initial records.
    std::string initial;
    for (int i = 0; i < 6; ++i) initial += tokenLine(i, "gen0");
    writeFile(logPath, initial);

    Tailer tailer(cfg, clock);
    std::vector<Batch> firstBatches = cycle(tailer);
    std::vector<std::string> firstTexts = eventTexts(firstBatches);
    CHECK(extractTokens(firstTexts) == rangeIds(0, 6));
    for (const Batch& batch : firstBatches) tailer.ackBatch(batch.id);

    const CheckpointKey oldKey = tailer.currentKey();
    CHECK_EQ(tailer.checkpointStore().getOrZero(oldKey), initial.size());
    const std::uint64_t oldInode = oldKey.inode;

    // Race sequence: append to the live path, then rename (logrotate style).
    std::string preRenameTail;
    for (int i = 6; i < 9; ++i) preRenameTail += tokenLine(i, "gen0-tail");
    appendFile(logPath, preRenameTail);

    CHECK_EQ(::rename(logPath.c_str(), rotatedPath.c_str()), 0);

    // The still-open writer fd (simulated by writing the renamed inode path)
    // keeps appending to the OLD inode after the rename.
    std::string postRenameTail;
    for (int i = 9; i < 12; ++i) postRenameTail += tokenLine(i, "old-inode-fd");
    appendFile(rotatedPath, postRenameTail);

    // New path is created with a brand-new inode and generation content.
    std::string newGeneration;
    for (int i = 12; i < 18; ++i) newGeneration += tokenLine(i, "gen1-new");
    writeFile(logPath, newGeneration);

    // One poll must detect the inode change, drain the old handle to EOF,
    // flush the old trailing event, then read the new file.
    PollResult pollResult = tailer.poll();
    CHECK(pollResult.rotated);
    CHECK(!pollResult.truncated);
    CHECK(pollResult.bytesRead > 0U);
    tailer.flushPending();

    std::vector<Batch> rotatedBatches = drainBatches(tailer);
    std::vector<std::string> rotatedTexts = eventTexts(rotatedBatches);
    CHECK(extractTokens(rotatedTexts) == rangeIds(6, 18));

    // Delivery ordering / generation grouping: every old-inode batch precedes
    // every new-inode batch and keys match the expected generations.
    std::size_t oldBatches = 0;
    for (const Batch& batch : rotatedBatches) {
        if (batch.source.inode == oldInode) {
            ++oldBatches;
            CHECK(batch.source.fp == oldKey.fp);
        } else {
            CHECK_EQ(batch.source.inode, tailer.currentKey().inode);
            CHECK(batch.source.fp != oldKey.fp);
        }
    }
    CHECK(oldBatches > 0U);
    // The old generation contributed exactly tokens 6..11 (6 events).
    std::vector<int> oldTokens;
    std::vector<int> newTokens;
    for (const Batch& batch : rotatedBatches) {
        std::vector<std::string> texts;
        for (const LogEvent& e : batch.events) texts.push_back(e.text);
        if (batch.source.inode == oldInode) {
            auto ids = extractTokens(texts);
            oldTokens.insert(oldTokens.end(), ids.begin(), ids.end());
        } else {
            auto ids = extractTokens(texts);
            newTokens.insert(newTokens.end(), ids.begin(), ids.end());
        }
    }
    CHECK(oldTokens == rangeIds(6, 12));
    CHECK(newTokens == rangeIds(12, 18));

    // Ack in delivery order: both generation checkpoints advance precisely.
    for (const Batch& batch : rotatedBatches) tailer.ackBatch(batch.id);

    const std::uint64_t oldFinalSize =
        initial.size() + preRenameTail.size() + postRenameTail.size();
    FileInfo oldInfo;
    CHECK(statFile(rotatedPath, oldInfo));
    CHECK_EQ(oldInfo.size, oldFinalSize);
    CHECK_EQ(tailer.checkpointStore().getOrZero(oldKey), oldFinalSize);

    const CheckpointKey newKey = tailer.currentKey();
    CHECK_EQ(newKey.inode, newKey.inode);  // sanity
    CHECK(tailer.checkpointStore().get(newKey).has_value());
    CHECK_EQ(tailer.checkpointStore().getOrZero(newKey), newGeneration.size());

    // No duplicates across the whole session: union of tokens is exactly 0..17.
    std::vector<std::string> allTexts = firstTexts;
    allTexts.insert(allTexts.end(), rotatedTexts.begin(), rotatedTexts.end());
    CHECK(extractTokens(allTexts) == rangeIds(0, 18));
}

TEST(RotationThenNoMoreDataIsIdle) {
    TempDir dir("tailer-rotation-idle");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";
    ManualTimeSource clock;
    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 64;
    cfg.parser = stackParserConfig();

    writeFile(logPath, tokenLine(0, "a") + tokenLine(1, "a"));
    Tailer tailer(cfg, clock);
    auto first = cycle(tailer);
    CHECK_EQ(eventTexts(first).size(), 2U);
    for (auto& b : first) tailer.ackBatch(b.id);

    CHECK_EQ(::rename(logPath.c_str(), (dir.str() + "/app.log.1").c_str()), 0);
    writeFile(logPath, tokenLine(2, "b"));

    PollResult pr = tailer.poll();
    tailer.flushPending();
    auto second = drainBatches(tailer);
    CHECK(pr.rotated);
    CHECK(extractTokens(eventTexts(second)) == rangeIds(2, 3));

    // Further polls with no changes produce nothing and do not rotate again.
    PollResult idle = tailer.poll();
    CHECK(!idle.rotated);
    CHECK(drainBatches(tailer).empty());
}
