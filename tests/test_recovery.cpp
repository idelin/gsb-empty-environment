#include "test_framework.hpp"
#include "test_util.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace aries;
using namespace aries_test;

namespace {

constexpr size_t kRecordLen = 16;
constexpr uint32_t kPages = 2;
constexpr uint32_t kSlotsPerPage = 8;

std::vector<uint8_t> initialBytes(PageId page, SlotId slot) {
    return fixedPayload(0x40, static_cast<uint64_t>(page) * 1000U + slot,
                        static_cast<uint64_t>(slot) * 13U + 1U, kRecordLen);
}

// Creates pages and fills every slot with a deterministic initial payload via
// one committed setup transaction, then flushes all pages and writes an empty
// (clean) checkpoint.
void setupBaseline(const std::string& dir) {
    auto db = openDatabase(dir, nullptr, true);
    for (PageId p = 0; p < kPages; ++p) {
        REQUIRE_EQ(db->createPage(), p);
    }
    TxId setup = db->begin();
    for (PageId p = 0; p < kPages; ++p) {
        for (SlotId s = 0; s < kSlotsPerPage; ++s) {
            SlotId id = db->insertSlot(setup, p, initialBytes(p, s));
            REQUIRE_EQ(id, s);
        }
    }
    db->commit(setup);
    db->flushAllDirty();
    db->checkpoint();
}

std::vector<uint8_t> readBytes(Database& db, PageId p, SlotId s) {
    auto image = db.readSlot(p, s);
    REQUIRE(image.has_value());
    return image->data;
}

RecoveryStats finalRecover(const std::string& dir) {
    auto db = openDatabase(dir, nullptr, false);
    RecoveryStats stats = db->recover();
    // A second recovery must be a complete no-op.
    RecoveryStats again = db->recover();
    REQUIRE_EQ(again.clrs_written, 0U);
    REQUIRE_EQ(again.end_records_written, 0U);
    REQUIRE_EQ(again.redo_applied, 0U);
    return stats;
}

}  // namespace

TEST_CASE("recovery", "committed_update_survives_crash_and_recovery") {
    TempDir dir("rec-commit");
    setupBaseline(dir.str());

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        const std::vector<uint8_t> value = fixedPayload(0x01, 1, 2, kRecordLen);
        db->updateSlot(tx, 0, 0, value);
        db->commit(tx);
        // Simulate crash by abandoning the engine without flushing pages.
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.completed);
    REQUIRE_EQ(stats.clrs_written, 0U);
    REQUIRE_EQ(stats.end_records_written, 0U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 0) == fixedPayload(0x01, 1, 2, kRecordLen));
    REQUIRE(readBytes(*db, 0, 1) == initialBytes(0, 1));
    REQUIRE(db->committedTransactionIds().size() >= 2U);  // setup + tx

    std::vector<std::string> errors = clrChainErrors(readWal(dir.str()));
    REQUIRE(errors.empty());
}

TEST_CASE("recovery", "uncommitted_update_rolled_back_when_page_never_flushed") {
    TempDir dir("rec-rollback-mem");
    setupBaseline(dir.str());
    const std::vector<uint8_t> dirty = fixedPayload(0xEE, 9, 9, kRecordLen);

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 1, 3, dirty);
        // No commit, no page flush: crash loses the buffer copy.
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 1U);
    REQUIRE_EQ(stats.end_records_written, 1U);
    REQUIRE(stats.redo_applied >= 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 1, 3) == initialBytes(1, 3));
    REQUIRE(readBytes(*db, 1, 4) == initialBytes(1, 4));

    const std::vector<LogRecord> wal = readWal(dir.str());
    REQUIRE(clrChainErrors(wal).empty());
    size_t clr_count = 0;
    for (const LogRecord& r : wal) if (r.type == LogType::Clr) ++clr_count;
    REQUIRE_EQ(clr_count, 1U);
}

TEST_CASE("recovery", "steal_flushed_uncommitted_page_uses_page_lsn_gate") {
    TempDir dir("rec-steal");
    setupBaseline(dir.str());
    const std::vector<uint8_t> dirty = fixedPayload(0xDD, 3, 3, kRecordLen);

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 0, 2, dirty);
        // STEAL: an uncommitted dirty page is forced to disk before crash.
        db->flushPage(0);
    }

    // The durable page already contains the uncommitted image with page_lsn
    // equal to the UPDATE LSN, so Redo must skip that record.
    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 1U);
    REQUIRE(stats.redo_skipped >= 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 2) == initialBytes(0, 2));
    REQUIRE(clrChainErrors(readWal(dir.str())).empty());
}

TEST_CASE("recovery", "nested_crash_after_clr_log_before_page_flush") {
    TempDir dir("rec-nested-clrlog");
    setupBaseline(dir.str());
    const std::vector<uint8_t> v1 = fixedPayload(0x11, 1, 1, kRecordLen);
    const std::vector<uint8_t> v2 = fixedPayload(0x22, 2, 2, kRecordLen);

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 0, 0, v1);
        db->updateSlot(tx, 0, 0, v2);  // Chain: U1 -> U2.
    }

    const std::vector<LogRecord> wal_at_crash = readWal(dir.str());
    std::vector<Lsn> baseline_and_work_updates;
    for (const LogRecord& r : wal_at_crash) {
        if (r.type == LogType::Update) baseline_and_work_updates.push_back(r.lsn);
    }
    REQUIRE_EQ(baseline_and_work_updates.size(), 18U);  // 16 setup + 2 work.
    const Lsn u1_lsn = baseline_and_work_updates[16];
    const Lsn u2_lsn = baseline_and_work_updates[17];

    // First recovery crashes right after the first CLR frame is durable,
    // before the compensated page is written.
    CrashPlan plan1;
    plan1.crashOn(CrashPoint::WalAppended, 1, LogType::Clr);
    REQUIRE(recoverWithPlan(dir.str(), plan1));
    REQUIRE(plan1.fired());

    // Second recovery run completes the rollback.
    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.clrs_written, 1U);  // Only the remaining U1 compensation.

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 0) == initialBytes(0, 0));

    const std::vector<LogRecord> wal = readWal(dir.str());
    REQUIRE(clrChainErrors(wal).empty());

    // Exactly one CLR per UPDATE (no duplicated compensation).
    std::vector<const LogRecord*> clrs;
    for (const LogRecord& r : wal) {
        if (r.type == LogType::Clr) clrs.push_back(&r);
    }
    REQUIRE_EQ(clrs.size(), 2U);
    // First CLR (written by the crashed attempt) compensated U2 and carried
    // undo_next = U1's LSN; the second CLR compensated U1 and terminated.
    REQUIRE_EQ(clrs[0]->compensated_lsn, u2_lsn);
    REQUIRE_EQ(clrs[0]->undo_next_lsn, u1_lsn);
    REQUIRE_EQ(clrs[1]->compensated_lsn, u1_lsn);
    REQUIRE_EQ(clrs[1]->undo_next_lsn, Lsn{0});
}

TEST_CASE("recovery", "nested_crash_after_complete_clr_step_converges") {
    TempDir dir("rec-nested-clrdone");
    setupBaseline(dir.str());

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 0, 5, fixedPayload(0x55, 5, 5, kRecordLen));
    }

    CrashPlan plan1;
    plan1.crashOn(CrashPoint::UndoClrDone, 1);
    REQUIRE(recoverWithPlan(dir.str(), plan1));

    // A second nested crash at Analysis, then a clean final recovery.
    CrashPlan plan2;
    plan2.crashOn(CrashPoint::AnalysisDone, 1);
    REQUIRE(recoverWithPlan(dir.str(), plan2));

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.clrs_written, 0U);  // The single CLR was fully durable.
    REQUIRE_EQ(stats.end_records_written, 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 5) == initialBytes(0, 5));
    REQUIRE(clrChainErrors(readWal(dir.str())).empty());
}

TEST_CASE("recovery", "crash_during_online_abort_resumes_from_clr_chain") {
    TempDir dir("rec-online-abort-crash");
    setupBaseline(dir.str());
    const std::vector<uint8_t> v1 = fixedPayload(0xA1, 1, 1, kRecordLen);
    const std::vector<uint8_t> v2 = fixedPayload(0xA2, 2, 2, kRecordLen);

    {
        CrashController controller;
        CrashPlan plan;
        // Crash inside the first CLR append of the online abort, after the
        // ABORT record and the first CLR frame are durable.
        plan.crashOn(CrashPoint::WalAppended, 1, LogType::Clr);
        auto db = openDatabase(dir.str(), &controller, false);

        TxId tx = db->begin();
        db->updateSlot(tx, 0, 0, v1);
        db->updateSlot(tx, 0, 0, v2);

        plan.install(controller);
        bool crashed = false;
        try {
            db->abort(tx);
        } catch (const InjectedCrash&) {
            crashed = true;
        }
        REQUIRE(crashed);
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.completed);
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 1U);  // The U1 compensation only.

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 0) == initialBytes(0, 0));

    const std::vector<LogRecord> wal = readWal(dir.str());
    REQUIRE(clrChainErrors(wal).empty());
    size_t clr_count = 0;
    size_t abort_count = 0;
    for (const LogRecord& r : wal) {
        if (r.type == LogType::Clr) ++clr_count;
        if (r.type == LogType::Abort) ++abort_count;
    }
    REQUIRE_EQ(clr_count, 2U);
    REQUIRE_EQ(abort_count, 1U);
}

TEST_CASE("recovery", "priority_queue_undoes_in_descending_lsn_order") {
    TempDir dir("rec-heap-order");
    setupBaseline(dir.str());

    {
        auto db = openDatabase(dir.str());
        TxId t1 = db->begin();
        TxId t2 = db->begin();
        db->updateSlot(t1, 0, 0, fixedPayload(0xA1, 1, 0, kRecordLen));
        db->updateSlot(t2, 0, 1, fixedPayload(0xB1, 2, 0, kRecordLen));
        db->updateSlot(t1, 0, 0, fixedPayload(0xA2, 1, 1, kRecordLen));
    }

    // The three workload UPDATEs are the last UPDATE records before recovery.
    std::vector<Lsn> work_update_lsns;
    const std::vector<LogRecord> wal_at_crash = readWal(dir.str());
    for (auto it = wal_at_crash.rbegin();
         it != wal_at_crash.rend() && work_update_lsns.size() < 3U; ++it) {
        if (it->type == LogType::Update) {
            work_update_lsns.push_back(it->lsn);
        }
    }
    std::reverse(work_update_lsns.begin(), work_update_lsns.end());
    REQUIRE_EQ(work_update_lsns.size(), 3U);

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.victims, 2U);
    REQUIRE_EQ(stats.clrs_written, 3U);

    const std::vector<LogRecord> wal = readWal(dir.str());
    std::vector<Lsn> clr_compensated;
    for (const LogRecord& r : wal) {
        if (r.type == LogType::Clr) {
            clr_compensated.push_back(r.compensated_lsn);
        }
    }
    // Expected issuance order is [U_a, U_b, U_c]; global undo order is the
    // descending LSN sequence [U_c, U_b, U_a].
    std::vector<Lsn> expected = work_update_lsns;
    std::reverse(expected.begin(), expected.end());
    REQUIRE(clr_compensated == expected);
    REQUIRE(clrChainErrors(wal).empty());

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 0) == initialBytes(0, 0));
    REQUIRE(readBytes(*db, 0, 1) == initialBytes(0, 1));
}

TEST_CASE("recovery", "checkpoint_rebuilds_dpt_att_and_rec_lsn") {
    TempDir dir("rec-checkpoint");
    setupBaseline(dir.str());

    const Lsn scenario_update = [&] {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 1, 2, fixedPayload(0xC1, 1, 2, kRecordLen));
        db->checkpoint();  // Fuzzy checkpoint while the tx is active/dirty.
        const std::vector<LogRecord> wal = readWal(dir.str());
        for (auto it = wal.rbegin(); it != wal.rend(); ++it) {
            if (it->type == LogType::Update) return it->lsn;
        }
        return Lsn{0};
    }();
    REQUIRE(scenario_update != 0);

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.checkpoint_found);
    REQUIRE_EQ(stats.redo_start_lsn, scenario_update);
    REQUIRE_EQ(stats.dpt_size, 1U);
    REQUIRE(stats.redo_applied >= 1U);
    REQUIRE_EQ(stats.victims, 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 1, 2) == initialBytes(1, 2));
}

TEST_CASE("recovery", "checkpoint_after_flush_has_empty_dpt_but_still_undoes") {
    TempDir dir("rec-cp-flushed");
    setupBaseline(dir.str());

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        db->updateSlot(tx, 0, 3, fixedPayload(0xF1, 0, 3, kRecordLen));
        db->flushPage(0);  // Dirty page reaches disk; DPT entry is cleared.
        db->checkpoint();  // Checkpoint snapshots an empty DPT, active ATT.
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.checkpoint_found);
    REQUIRE_EQ(stats.redo_start_lsn, Lsn{0});  // Empty DPT.
    REQUIRE_EQ(stats.redo_applied, 0U);
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 3) == initialBytes(0, 3));
}

TEST_CASE("recovery", "crash_between_checkpoint_begin_and_end_uses_last_complete") {
    TempDir dir("rec-cp-half");
    setupBaseline(dir.str());  // Writes one complete baseline checkpoint.

    Lsn last_complete_cp_end = 0;
    {
        const std::vector<LogRecord> wal = readWal(dir.str());
        for (const LogRecord& record : wal) {
            if (record.type == LogType::EndCheckpoint) {
                last_complete_cp_end = record.lsn;
            }
        }
    }
    REQUIRE(last_complete_cp_end != 0);

    {
        CrashController controller;
        CrashPlan plan;
        plan.crashOn(CrashPoint::WalAppended, 1, LogType::BeginCheckpoint);
        plan.install(controller);
        auto db = openDatabase(dir.str(), &controller, false);
        TxId tx = db->begin();
        db->updateSlot(tx, 0, 0, fixedPayload(0xC9, 1, 1, kRecordLen));

        bool crashed = false;
        try {
            db->checkpoint();  // Crashes after BEGIN frame, before END frame.
        } catch (const InjectedCrash&) {
            crashed = true;
        }
        REQUIRE(crashed);
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.completed);
    REQUIRE(stats.checkpoint_found);
    REQUIRE_EQ(stats.checkpoint_end_lsn, last_complete_cp_end);
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 1U);

    auto db = openDatabase(dir.str());
    REQUIRE(readBytes(*db, 0, 0) == initialBytes(0, 0));
    REQUIRE(clrChainErrors(readWal(dir.str())).empty());
}

TEST_CASE("recovery", "redo_creates_missing_page_and_applies_logged_image") {
    TempDir dir("rec-missing-page");
    const std::string wal_path = dir.str() + "/wal.log";

    SlotImage image;
    {
        SlottedPage page = SlottedPage::empty(7);
        SlotId id = page.insertSlot(patternPayload(123, 40));
        image = *page.slotImage(id);
    }

    {
        Wal wal(wal_path, false, nullptr);
        LogRecord update;
        update.type = LogType::Update;
        update.txid = 7;
        update.prev_lsn = 0;
        update.page_id = 7;
        update.slot_id = 0;
        update.after = image;
        Lsn ulsn = wal.append(update);

        LogRecord commit;
        commit.type = LogType::Commit;
        commit.txid = 7;
        commit.prev_lsn = ulsn;
        wal.append(commit);

        LogRecord end;
        end.type = LogType::End;
        end.txid = 7;
        end.prev_lsn = ulsn + 1U;
        wal.append(end);
    }

    // No pages.dat exists yet: recovery must create page 7 from the log.
    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE(stats.completed);
    REQUIRE(stats.pages_created_by_redo >= 1U);

    auto db = openDatabase(dir.str());
    auto got = db->readSlot(7, 0);
    REQUIRE(got.has_value());
    REQUIRE(got->data == image.data);
}

TEST_CASE("recovery", "slot_lock_conflict_is_enforced") {
    TempDir dir("rec-locks");
    setupBaseline(dir.str());

    auto db = openDatabase(dir.str());
    TxId t1 = db->begin();
    TxId t2 = db->begin();
    db->updateSlot(t1, 0, 0, fixedPayload(1, 1, 1, kRecordLen));
    REQUIRE_THROWS(db->updateSlot(t2, 0, 0, fixedPayload(2, 2, 2, kRecordLen)),
                   LockConflict);
    // A different slot on the same page is fine.
    db->updateSlot(t2, 0, 1, fixedPayload(2, 2, 2, kRecordLen));
    db->commit(t1);
    // After release, t2 can update the formerly locked slot.
    db->updateSlot(t2, 0, 0, fixedPayload(3, 3, 3, kRecordLen));
    db->commit(t2);

    RecoveryStats stats = db->recover();
    REQUIRE(stats.completed);
    REQUIRE_EQ(stats.clrs_written, 0U);
    REQUIRE(readBytes(*db, 0, 0) == fixedPayload(3, 3, 3, kRecordLen));
    REQUIRE(readBytes(*db, 0, 1) == fixedPayload(2, 2, 2, kRecordLen));
}

TEST_CASE("recovery", "variable_length_insert_growth_and_delete_undo") {
    TempDir dir("rec-variable");
    setupBaseline(dir.str());

    const std::vector<uint8_t> small(8, 0x10);
    const std::vector<uint8_t> large(512, 0x20);

    {
        auto db = openDatabase(dir.str());
        TxId tx = db->begin();
        // Insert a variable-length slot (slot id 8 on page 0).
        SlotId inserted = db->insertSlot(tx, 0, small);
        REQUIRE_EQ(inserted, SlotId{8});
        // Grow it beyond its original region: relocation is logged with the
        // full before/after physical images.
        db->updateSlot(tx, 0, inserted, large);
        // Delete a baseline slot.
        db->eraseSlot(tx, 0, 1);
        // Crash before commit.
    }

    RecoveryStats stats = finalRecover(dir.str());
    REQUIRE_EQ(stats.victims, 1U);
    REQUIRE_EQ(stats.clrs_written, 3U);  // grow-update, insert, erase.

    auto db = openDatabase(dir.str());
    // The grown/inserted slot is tombstoned by undo of the insert.
    const auto inserted_slot = db->readSlot(0, 8);
    REQUIRE(!inserted_slot.has_value() || inserted_slot->length == 0);
    // The erased baseline slot is restored with its original bytes.
    REQUIRE(readBytes(*db, 0, 1) == initialBytes(0, 1));
    REQUIRE(readBytes(*db, 0, 0) == initialBytes(0, 0));
    REQUIRE(clrChainErrors(readWal(dir.str())).empty());
}
