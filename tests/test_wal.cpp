#include "test_framework.hpp"
#include "test_util.hpp"

#include <fstream>

using namespace aries;
using namespace aries_test;

namespace {

LogRecord makeUpdate(Lsn lsn_placeholder, TxId tx, PageId page, SlotId slot,
                      std::vector<uint8_t> after) {
    LogRecord record;
    record.type = LogType::Update;
    record.txid = tx;
    record.prev_lsn = 0;
    record.page_id = page;
    record.slot_id = slot;
    SlotImage image;
    image.offset = 100;
    image.length = static_cast<uint16_t>(after.size());
    image.data = std::move(after);
    record.after = image;
    (void)lsn_placeholder;
    return record;
}

}  // namespace

TEST_CASE("wal", "append_scan_roundtrip_and_lsn_sequence") {
    TempDir dir("wal-roundtrip");
    {
        Wal wal(dir.str() + "/wal.log", true, nullptr);
        LogRecord u1 = makeUpdate(0, 1, 0, 0, {10, 20, 30});
        REQUIRE_EQ(wal.append(u1), Lsn{1});
        REQUIRE_EQ(u1.lsn, Lsn{1});

        LogRecord commit;
        commit.type = LogType::Commit;
        commit.txid = 1;
        commit.prev_lsn = 1;
        REQUIRE_EQ(wal.append(commit), Lsn{2});

        LogRecord cp_begin;
        cp_begin.type = LogType::BeginCheckpoint;
        REQUIRE_EQ(wal.append(cp_begin), Lsn{3});

        LogRecord cp_end;
        cp_end.type = LogType::EndCheckpoint;
        cp_end.begin_checkpoint_lsn = 3;
        cp_end.dpt.push_back(DptEntry{0, 1});
        cp_end.att.push_back(AttEntry{1, 2, 0, 0});
        REQUIRE_EQ(wal.append(cp_end), Lsn{4});
        REQUIRE_EQ(wal.nextLsn(), Lsn{5});
    }

    std::vector<LogRecord> records = scanWalFile(dir.str() + "/wal.log");
    REQUIRE_EQ(records.size(), 4U);
    REQUIRE_EQ(records[0].type, LogType::Update);
    REQUIRE_EQ(records[0].lsn, Lsn{1});
    REQUIRE(records[0].after.has_value());
    const std::vector<uint8_t> expected_after = {10, 20, 30};
    REQUIRE(records[0].after->data == expected_after);
    REQUIRE_EQ(records[3].type, LogType::EndCheckpoint);
    REQUIRE_EQ(records[3].begin_checkpoint_lsn, Lsn{3});
    REQUIRE_EQ(records[3].dpt.size(), 1U);
    REQUIRE_EQ(records[3].dpt[0].page_id, PageId{0});
    REQUIRE_EQ(records[3].dpt[0].rec_lsn, Lsn{1});
    REQUIRE_EQ(records[3].att.size(), 1U);
    REQUIRE_EQ(records[3].att[0].tx_id, TxId{1});

    // Reopen: LSN allocation continues and the in-memory index works.
    {
        Wal wal(dir.str() + "/wal.log", true, nullptr);
        REQUIRE_EQ(wal.nextLsn(), Lsn{5});
        LogRecord end;
        end.type = LogType::End;
        end.txid = 1;
        end.prev_lsn = 2;
        REQUIRE_EQ(wal.append(end), Lsn{5});
        const LogRecord* found = wal.find(Lsn{4});
        REQUIRE(found != nullptr);
        REQUIRE_EQ(found->type, LogType::EndCheckpoint);
        REQUIRE(wal.find(Lsn{99}) == nullptr);
    }
    REQUIRE_EQ(scanWalFile(dir.str() + "/wal.log").size(), 5U);
}

TEST_CASE("wal", "torn_and_corrupt_tail_is_truncated") {
    TempDir dir("wal-torn");
    const std::string path = dir.str() + "/wal.log";
    {
        Wal wal(path, false, nullptr);
        LogRecord u = makeUpdate(0, 1, 0, 0, patternPayload(1, 8));
        wal.append(u);
        LogRecord u2 = makeUpdate(0, 1, 0, 1, patternPayload(2, 8));
        wal.append(u2);
    }
    REQUIRE_EQ(scanWalFile(path).size(), 2U);

    // Append a partial frame (torn write).
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        const unsigned char garbage[] = {'A', 'R', 'L', '1', 0x10U, 0, 0, 0,
                                         0, 0, 0, 0, 0xAAU, 0xBBU};
        out.write(reinterpret_cast<const char*>(garbage), sizeof(garbage));
    }
    REQUIRE_EQ(scanWalFile(path).size(), 2U);

    // Append a complete frame with a bad CRC.
    {
        std::vector<uint8_t> payload = {1, 2, 3, 4, 5};
        std::vector<uint8_t> frame = buildWalFrame(payload);
        frame[frame.size() - 1] ^= 0xFF;  // Corrupt the last payload byte
                                           // without touching the CRC header.
        std::ofstream out(path, std::ios::binary | std::ios::app);
        out.write(reinterpret_cast<const char*>(frame.data()),
                  static_cast<std::streamsize>(frame.size()));
    }
    REQUIRE_EQ(scanWalFile(path).size(), 2U);
}

TEST_CASE("wal", "clr_record_serializes_undo_next_lsn") {
    TempDir dir("wal-clr");
    const std::string path = dir.str() + "/wal.log";
    {
        Wal wal(path, false, nullptr);
        LogRecord clr;
        clr.type = LogType::Clr;
        clr.txid = 9;
        clr.prev_lsn = 7;
        clr.page_id = 2;
        clr.slot_id = 4;
        clr.undo_next_lsn = 5;
        clr.compensated_lsn = 8;
        SlotImage restore;
        restore.offset = 200;
        restore.length = 4;
        restore.data = {1, 1, 1, 1};
        clr.before = restore;
        wal.append(clr);
    }
    std::vector<LogRecord> records = scanWalFile(path);
    REQUIRE_EQ(records.size(), 1U);
    const LogRecord& parsed = records[0];
    REQUIRE_EQ(parsed.type, LogType::Clr);
    REQUIRE_EQ(parsed.undo_next_lsn, Lsn{5});
    REQUIRE_EQ(parsed.compensated_lsn, Lsn{8});
    REQUIRE(parsed.before.has_value());
    REQUIRE_EQ(parsed.before->offset, uint16_t{200});
    const std::vector<uint8_t> expected_restore = {1, 1, 1, 1};
    REQUIRE(parsed.before->data == expected_restore);
}
