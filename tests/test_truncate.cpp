#include "minitest.hpp"
#include "test_util.hpp"

#include <filesystem>

using namespace tailer;
using namespace testutil;

namespace fs = std::filesystem;

TEST(CopyTruncateSizeShrinkResetsToNewFingerprintGeneration) {
    TempDir dir("tailer-truncate");
    const std::string logPath = dir.str() + "/app.log";
    const std::string backupPath = dir.str() + "/app.log.1";
    const std::string stateDir = dir.str() + "/state";

    ManualTimeSource clock;
    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 16;
    cfg.memoryRingCapacity = 16;
    cfg.batchMaxEvents = 2;
    cfg.parser = stackParserConfig(1u << 20, 600000);

    std::string gen1;
    for (int i = 0; i < 8; ++i) gen1 += tokenLine(i, "first-generation-head-aaaaaaaa");
    writeFile(logPath, gen1);

    Tailer tailer(cfg, clock);
    std::vector<Batch> first = cycle(tailer);
    CHECK(extractTokens(eventTexts(first)) == rangeIds(0, 8));
    for (const Batch& b : first) tailer.ackBatch(b.id);

    const CheckpointKey oldKey = tailer.currentKey();
    const std::uint64_t sameInode = oldKey.inode;
    CHECK_EQ(tailer.checkpointStore().getOrZero(oldKey), gen1.size());

    // logrotate CopyTruncate: copy the current file aside, then truncate the
    // live path and rewrite new content in place (same inode).
    fs::copy_file(logPath, backupPath, fs::copy_options::overwrite_existing);
    std::string gen2;
    for (int i = 1000; i < 1006; ++i) {
        gen2 += tokenLine(i, "second-generation-head-bbbbbbbb");
    }
    writeFile(logPath, gen2);  // ofstream truncates then writes; inode unchanged

    FileInfo afterTruncate;
    CHECK(statFile(logPath, afterTruncate));
    CHECK_EQ(afterTruncate.inode, sameInode);  // in-place truncate keeps inode
    CHECK(afterTruncate.size < gen1.size());  // size signal window

    PollResult pr = tailer.poll();
    CHECK(!pr.rotated);
    CHECK(pr.truncated);                 // size < read offset
    CHECK(pr.fingerprintReset);          // head fingerprint mismatch
    tailer.flushPending();

    std::vector<Batch> second = drainBatches(tailer);
    std::vector<std::string> secondTexts = eventTexts(second);
    CHECK(extractTokens(secondTexts) == rangeIds(1000, 1006));

    const CheckpointKey newKey = tailer.currentKey();
    CHECK_EQ(newKey.inode, sameInode);       // same inode ...
    CHECK(newKey.fp != oldKey.fp);           // ... but new fingerprint key

    // Old generation checkpoint is untouched; new generation advances from 0.
    CHECK_EQ(tailer.checkpointStore().getOrZero(oldKey), gen1.size());
    for (const Batch& b : second) tailer.ackBatch(b.id);
    CHECK_EQ(tailer.checkpointStore().getOrZero(newKey), gen2.size());

    // Phase-2 delivery must not resurrect old generation tokens.
    std::string joinedSecond;
    for (const std::string& text : secondTexts) {
        joinedSecond += text;
        joinedSecond += '\n';
    }
    for (int oldId = 0; oldId < 8; ++oldId) {
        char marker[32];
        std::snprintf(marker, sizeof(marker), "TOKEN-%04d", oldId);
        CHECK(joinedSecond.find(marker) == std::string::npos);
    }

    // A fresh tailer resumes the new generation at its committed end.
    ManualTimeSource clock2;
    Tailer restarted(cfg, clock2);
    auto idle = cycle(restarted);
    CHECK(idle.empty());
    CHECK(restarted.currentKey() == newKey);
    CHECK_EQ(restarted.currentReadOffset(), gen2.size());
}

TEST(CopyTruncateFingerprintSignalWhenSizeGrewPastOffset) {
    TempDir dir("tailer-truncate-fp");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    ManualTimeSource clock;
    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 32;
    cfg.parser = stackParserConfig();

    // Small first generation.
    std::string gen1 = tokenLine(0, "small-head-cccc") + tokenLine(1, "small-head-cccc");
    writeFile(logPath, gen1);

    Tailer tailer(cfg, clock);
    auto first = cycle(tailer);
    CHECK_EQ(eventTexts(first).size(), 2U);
    for (const Batch& b : first) tailer.ackBatch(b.id);
    const CheckpointKey oldKey = tailer.currentKey();

    // Truncate + rewrite with content LARGER than the old read offset before
    // the next poll: the size-shrink signal is absent but the 256-byte
    // fingerprint mismatch must still detect the generation change.
    std::string gen2;
    for (int i = 2000; i < 2400; ++i) gen2 += tokenLine(i, "large-rewrite-head-dddd");
    CHECK(gen2.size() > gen1.size());
    writeFile(logPath, gen2);

    PollResult pr = tailer.poll();
    CHECK(!pr.rotated);
    CHECK(!pr.truncated);            // size never went below read offset at scan
    CHECK(pr.fingerprintReset);      // fingerprint signal fired
    tailer.flushPending();

    auto second = drainBatches(tailer);
    std::vector<int> ids = extractTokens(eventTexts(second));
    CHECK_EQ(ids.size(), 400U);
    CHECK(ids.front() == 2000);
    CHECK(ids.back() == 2399);

    const CheckpointKey newKey = tailer.currentKey();
    CHECK_EQ(newKey.inode, oldKey.inode);
    CHECK(newKey.fp != oldKey.fp);
    for (const Batch& b : second) tailer.ackBatch(b.id);
    CHECK_EQ(tailer.checkpointStore().getOrZero(newKey), gen2.size());
}

TEST(FreshTailerReadsEntireFileFromZero) {
    TempDir dir("tailer-truncate-fresh");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 8;
    cfg.parser = stackParserConfig();

    writeFile(logPath, tokenLine(3000, "head-eee") + tokenLine(3001, "head-eee"));
    ManualTimeSource clock;
    Tailer tailer(cfg, clock);
    auto batches = cycle(tailer);
    CHECK(extractTokens(eventTexts(batches)) == rangeIds(3000, 3002));
}

TEST(SmallFileGrowingPastFingerprintWindowDoesNotReset) {
    // Regression: a file whose initial size is below the 256-byte head window
    // must remain the same generation when append growth extends the window.
    // A hash-only comparison would falsely report CopyTruncate and replay from
    // offset zero (duplicate events).
    TempDir dir("tailer-small-grow");
    const std::string logPath = dir.str() + "/app.log";
    const std::string stateDir = dir.str() + "/state";

    ManualTimeSource clock;
    TailerConfig cfg;
    cfg.path = logPath;
    cfg.stateDir = stateDir;
    cfg.readChunkBytes = 11;
    cfg.memoryRingCapacity = 16;
    cfg.batchMaxEvents = 2;
    cfg.parser = stackParserConfig(1u << 20, 600000);

    // Two short records, total well under 256 bytes.
    std::string initial = tokenLine(0, "small") + tokenLine(1, "small");
    CHECK(initial.size() < kFingerprintHeadBytes);
    writeFile(logPath, initial);

    Tailer tailer(cfg, clock);
    auto first = cycle(tailer);
    CHECK(extractTokens(eventTexts(first)) == rangeIds(0, 2));
    for (const Batch& b : first) tailer.ackBatch(b.id);
    const CheckpointKey stableKey = tailer.currentKey();

    // Append enough records to cross the 256-byte head window before next poll.
    std::string grown;
    for (int i = 2; i < 8; ++i) grown += tokenLine(i, "small");
    appendFile(logPath, grown);
    CHECK(std::filesystem::file_size(logPath) > kFingerprintHeadBytes);

    PollResult pr = tailer.poll();
    tailer.flushPending();
    auto second = drainBatches(tailer);

    CHECK(!pr.rotated);
    CHECK(!pr.truncated);
    CHECK(!pr.fingerprintReset);
    CHECK(tailer.currentKey() == stableKey);  // generation identity stable
    CHECK(extractTokens(eventTexts(second)) == rangeIds(2, 8));  // no replay of 0..1

    for (const Batch& b : second) tailer.ackBatch(b.id);
    CHECK_EQ(tailer.checkpointStore().getOrZero(stableKey),
             initial.size() + grown.size());
}
