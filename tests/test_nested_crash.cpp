#include "test_framework.hpp"
#include "test_util.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using namespace aries;
using namespace aries_test;

namespace {

constexpr uint32_t kStressPages = 4;
constexpr uint32_t kStressSlots = 16;
constexpr size_t kStressRecordLen = 24;
constexpr uint32_t kTotalSlots = kStressPages * kStressSlots;

std::vector<uint8_t> stressInitial(uint64_t seed, PageId page, SlotId slot) {
    return fixedPayload(0x5A, seed ^ (static_cast<uint64_t>(page) << 16),
                        static_cast<uint64_t>(slot) * 31U + 7U,
                        kStressRecordLen);
}

std::vector<uint8_t> readFileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
}

std::string firstDifference(const std::vector<uint8_t>& a,
                            const std::vector<uint8_t>& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return "first byte difference at offset " + std::to_string(i) +
                   ": " + std::to_string(static_cast<unsigned>(a[i])) +
                   " vs " + std::to_string(static_cast<unsigned>(b[i])) +
                   " sizes " + std::to_string(a.size()) + "/" +
                   std::to_string(b.size());
        }
    }
    if (a.size() != b.size()) {
        return "size mismatch " + std::to_string(a.size()) + " vs " +
               std::to_string(b.size());
    }
    return "";
}

void setupStressBaseline(Database& db, uint64_t seed) {
    for (PageId p = 0; p < kStressPages; ++p) {
        REQUIRE_EQ(db.createPage(), p);
    }
    TxId setup = db.begin();
    for (PageId p = 0; p < kStressPages; ++p) {
        for (SlotId s = 0; s < kStressSlots; ++s) {
            const SlotId id =
                db.insertSlot(setup, p, stressInitial(seed, p, s));
            REQUIRE_EQ(id, s);
        }
    }
    db.commit(setup);
    db.flushAllDirty();
    db.checkpoint();
}

// Deterministic workload used by the byte-equivalence test: a clean baseline,
// then conflict-free transactions over disjoint slot ranges, with periodic
// STEAL page flushes and a scheduled crash on the K-th workload UPDATE.
bool runEquivalenceWorkload(const std::string& dir, uint64_t seed,
                            uint64_t crash_at_update) {
    CrashController controller;
    CrashPlan plan;
    auto db = openDatabase(dir, &controller, false);
    setupStressBaseline(*db, seed);

    constexpr uint32_t kTx = 6;
    constexpr uint32_t kSteps = 42;
    std::vector<TxId> txs;
    for (uint32_t t = 0; t < kTx; ++t) txs.push_back(db->begin());

    plan.crashOn(CrashPoint::WalAppended, crash_at_update, LogType::Update);
    plan.install(controller);

    bool crashed = false;
    try {
        for (uint32_t step = 0; step < kSteps; ++step) {
            const uint32_t tx_index = step % kTx;
            const uint32_t local = (step / kTx) % 6U;
            const uint32_t global_slot = tx_index * 6U + local;  // 0..35
            const PageId page = static_cast<PageId>(global_slot / kStressSlots);
            const SlotId slot = static_cast<SlotId>(global_slot % kStressSlots);
            const std::vector<uint8_t> value =
                fixedPayload(static_cast<uint8_t>(0x70U + tx_index), seed,
                            static_cast<uint64_t>(step) * 17U + local,
                            kStressRecordLen);
            db->updateSlot(txs[tx_index], page, slot, value);
            if (step % 3U == 0U) {
                db->flushPage(page);
            }
        }
    } catch (const InjectedCrash&) {
        crashed = true;
    }
    return crashed;
}

// The randomized multi-round workload. Phase 1 commits/aborts transactions on
// slots 0..31; phase 2 leaves six active transactions on disjoint slots
// 32..63 and crashes mid-way under an injected schedule.
bool runRandomizedWorkload(const std::string& dir, uint64_t seed,
                           uint64_t crash_at_phase2_update) {
    std::mt19937_64 rng(seed ^ 0xABCDEF123456789ULL);
    CrashController controller;
    CrashPlan plan;
    auto db = openDatabase(dir, &controller, false);
    setupStressBaseline(*db, seed);

    // Phase 1: short transactions that commit or abort sequentially.
    for (uint32_t c = 0; c < 8; ++c) {
        TxId tx = db->begin();
        const uint32_t ops = 2U + static_cast<uint32_t>(rng() % 3U);
        for (uint32_t op = 0; op < ops; ++op) {
            const uint32_t global_slot = static_cast<uint32_t>(rng() % 32U);
            const PageId page = static_cast<PageId>(global_slot / kStressSlots);
            const SlotId slot = static_cast<SlotId>(global_slot % kStressSlots);
            const std::vector<uint8_t> value =
                fixedPayload(static_cast<uint8_t>(0x80U + c), seed,
                             static_cast<uint64_t>(c) * 100U + op,
                             kStressRecordLen);
            db->updateSlot(tx, page, slot, value);
            if ((op + c) % 4U == 0U) db->flushPage(page);
        }
        if (rng() % 5U == 0U) {
            db->abort(tx);  // Exercises online ABORT + CLR + END.
        } else {
            db->commit(tx);
        }
    }

    // Phase 2: six long-lived active transactions with disjoint slot ranges.
    constexpr uint32_t kActiveTx = 6;
    constexpr uint32_t kPhase2Steps = 30;
    std::vector<TxId> active;
    for (uint32_t t = 0; t < kActiveTx; ++t) active.push_back(db->begin());

    plan.crashOn(CrashPoint::WalAppended, crash_at_phase2_update,
                 LogType::Update);
    plan.install(controller);

    bool crashed = false;
    try {
        for (uint32_t step = 0; step < kPhase2Steps; ++step) {
            const uint32_t tx_index = step % kActiveTx;
            const uint32_t local = step % 5U;
            const uint32_t global_slot = 32U + tx_index * 5U + local;
            const PageId page = static_cast<PageId>(global_slot / kStressSlots);
            const SlotId slot = static_cast<SlotId>(global_slot % kStressSlots);
            const std::vector<uint8_t> value =
                fixedPayload(static_cast<uint8_t>(0x90U + tx_index), seed,
                             static_cast<uint64_t>(step) * 13U + local,
                             kStressRecordLen);
            db->updateSlot(active[tx_index], page, slot, value);
            if (step % 3U == 0U) db->flushPage(page);
        }
    } catch (const InjectedCrash&) {
        crashed = true;
    }
    return crashed;
}

// Independent oracle: the converged database must equal replaying, in LSN
// order, every UPDATE whose transaction has a durable COMMIT record, starting
// from the deterministic initial slot images.
void verifyAgainstOracle(Database& db, const std::string& dir, uint64_t seed) {
    const std::vector<LogRecord> records = readWal(dir);

    std::set<TxId> committed;
    for (const LogRecord& r : records) {
        if (r.type == LogType::Commit) committed.insert(r.txid);
    }

    std::map<std::pair<PageId, SlotId>, std::vector<uint8_t>> expected;
    for (PageId p = 0; p < kStressPages; ++p) {
        for (SlotId s = 0; s < kStressSlots; ++s) {
            expected[{p, s}] = stressInitial(seed, p, s);
        }
    }
    for (const LogRecord& r : records) {
        if (r.type != LogType::Update) continue;
        if (committed.find(r.txid) == committed.end()) continue;
        REQUIRE(r.after.has_value());
        expected[{r.page_id, r.slot_id}] = r.after->data;
    }

    for (const auto& [key, value] : expected) {
        auto image = db.readSlot(key.first, key.second);
        REQUIRE(image.has_value());
        REQUIRE(image->data == value);
    }

    std::vector<TxId> observed = db.committedTransactionIds();
    std::vector<TxId> expected_committed(committed.begin(), committed.end());
    REQUIRE(observed == expected_committed);

    const std::vector<std::string> errors = clrChainErrors(records);
    REQUIRE(errors.empty());
}

}  // namespace

TEST_CASE("nested_crash", "byte_identical_page_and_wal_across_schedules") {
    for (uint64_t seed = 1; seed <= 3; ++seed) {
        TempDir dir_a("equiv-a-" + std::to_string(seed));
        TempDir dir_b("equiv-b-" + std::to_string(seed));
        TempDir dir_c("equiv-c-" + std::to_string(seed));

        const uint64_t crash_at = 10U + seed * 2U;
        REQUIRE(runEquivalenceWorkload(dir_a.str(), seed, crash_at));
        REQUIRE(runEquivalenceWorkload(dir_b.str(), seed, crash_at));
        REQUIRE(runEquivalenceWorkload(dir_c.str(), seed, crash_at));

        // A: plain full recovery.
        {
            auto db = openDatabase(dir_a.str(), nullptr, false);
            RecoveryStats stats = db->recover();
            REQUIRE(stats.completed);
            REQUIRE_EQ(db->recover().clrs_written, 0U);
        }

        // B: crash inside the first CLR step (log durable, page not flushed).
        {
            CrashPlan plan;
            plan.crashOn(CrashPoint::WalAppended, 1, LogType::Clr);
            REQUIRE(recoverWithPlan(dir_b.str(), plan));
            auto db = openDatabase(dir_b.str(), nullptr, false);
            REQUIRE(db->recover().completed);
            REQUIRE_EQ(db->recover().clrs_written, 0U);
        }

        // C: crash after one complete CLR step, then at Analysis, then finish.
        {
            CrashPlan p1;
            p1.crashOn(CrashPoint::UndoClrDone, 1);
            REQUIRE(recoverWithPlan(dir_c.str(), p1));
            CrashPlan p2;
            p2.crashOn(CrashPoint::AnalysisDone, 1);
            REQUIRE(recoverWithPlan(dir_c.str(), p2));
            auto db = openDatabase(dir_c.str(), nullptr, false);
            REQUIRE(db->recover().completed);
            REQUIRE_EQ(db->recover().clrs_written, 0U);
        }

        const std::vector<uint8_t> wal_a = readFileBytes(dir_a.str() + "/wal.log");
        const std::vector<uint8_t> wal_b = readFileBytes(dir_b.str() + "/wal.log");
        const std::vector<uint8_t> wal_c = readFileBytes(dir_c.str() + "/wal.log");
        const std::vector<uint8_t> pg_a = readFileBytes(dir_a.str() + "/pages.dat");
        const std::vector<uint8_t> pg_b = readFileBytes(dir_b.str() + "/pages.dat");
        const std::vector<uint8_t> pg_c = readFileBytes(dir_c.str() + "/pages.dat");

        std::string diff = firstDifference(wal_a, wal_b);
        REQUIRE(diff.empty());
        diff = firstDifference(wal_a, wal_c);
        REQUIRE(diff.empty());
        diff = firstDifference(pg_a, pg_b);
        REQUIRE(diff.empty());
        diff = firstDifference(pg_a, pg_c);
        REQUIRE(diff.empty());
    }
}

TEST_CASE("nested_crash", "randomized_multiround_convergence") {
    constexpr uint64_t kSeeds = 24;
    uint64_t total_workload_crashes = 0;
    uint64_t total_nested_crashes = 0;

    for (uint64_t seed = 1; seed <= kSeeds; ++seed) {
        TempDir dir("stress-" + std::to_string(seed));
        std::mt19937_64 rng(seed * 0x9E3779B97F4A7C15ULL);
        const uint64_t crash_at_phase2 = 4U + static_cast<uint64_t>(rng() % 10U);

        REQUIRE(runRandomizedWorkload(dir.str(), seed, crash_at_phase2));
        ++total_workload_crashes;

        // Two or three guaranteed nested recovery crashes at early boundaries.
        const uint32_t depth = 2U + static_cast<uint32_t>(seed % 2U);
        std::vector<std::function<void(CrashPlan&)>> windows;
        windows.push_back([](CrashPlan& p) {
            p.crashOn(CrashPoint::WalAppended, 1, LogType::Clr);
        });
        windows.push_back([](CrashPlan& p) {
            p.crashOn(CrashPoint::UndoClrDone, 1);
        });
        windows.push_back([](CrashPlan& p) {
            p.crashOn(CrashPoint::AnalysisDone, 1);
        });
        std::shuffle(windows.begin(), windows.end(), rng);
        for (uint32_t round = 0; round < depth; ++round) {
            CrashPlan plan;
            windows[round](plan);
            const bool fired = recoverWithPlan(dir.str(), plan);
            REQUIRE(fired);
            ++total_nested_crashes;
        }

        // Final clean recovery plus an idempotent second recovery.
        auto db = openDatabase(dir.str(), nullptr, false);
        RecoveryStats first = db->recover();
        REQUIRE(first.completed);
        RecoveryStats second = db->recover();
        REQUIRE(second.completed);
        REQUIRE_EQ(second.clrs_written, 0U);
        REQUIRE_EQ(second.end_records_written, 0U);
        REQUIRE_EQ(second.victims, 0U);
        REQUIRE_EQ(second.att_size_after_analysis, 0U);

        verifyAgainstOracle(*db, dir.str(), seed);
    }

    REQUIRE_EQ(total_workload_crashes, kSeeds);
    REQUIRE(total_nested_crashes >= 2U * kSeeds);
}

TEST_CASE("nested_crash", "deep_repeated_crash_chain_single_transaction") {
    TempDir dir("deep-chain");
    {
        auto db = openDatabase(dir.str(), nullptr, false);
        setupStressBaseline(*db, 123);
        TxId tx = db->begin();
        // Chain of five updates to the same slot.
        for (uint32_t i = 0; i < 5; ++i) {
            db->updateSlot(tx, 0, 0, fixedPayload(0xD0, 5, i, kStressRecordLen));
        }
    }

    // Alternate crash windows across four recovery attempts, each time only
    // one more CLR step can complete before the crash.
    for (uint32_t attempt = 0; attempt < 4; ++attempt) {
        CrashPlan plan;
        if (attempt % 2U == 0U) {
            plan.crashOn(CrashPoint::WalAppended, 1, LogType::Clr);
        } else {
            plan.crashOn(CrashPoint::UndoClrDone, 1);
        }
        REQUIRE(recoverWithPlan(dir.str(), plan));
    }

    auto db = openDatabase(dir.str(), nullptr, false);
    RecoveryStats stats = db->recover();
    REQUIRE(stats.completed);
    REQUIRE_EQ(stats.clrs_written, 1U);  // Four CLRs already durably written.
    REQUIRE_EQ(db->recover().clrs_written, 0U);

    auto image = db->readSlot(0, 0);
    REQUIRE(image.has_value());
    REQUIRE(image->data == stressInitial(123, 0, 0));
    REQUIRE(clrChainErrors(readWal(dir.str())).empty());
}
