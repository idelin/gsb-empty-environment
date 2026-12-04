// Comprehensive C++17 test suite for the MVCC undo-chain / Purge library.
// Build with the same strict flags as the library; zero third-party deps.

#include "mvcc/engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace mvcc;

namespace {

int g_checks = 0;
int g_failures = 0;

template <typename A, typename B>
void checkEqImpl(const char* expr_a, const char* expr_b, const A& actual,
                 const B& expected, const char* file, int line) {
  ++g_checks;
  if (!(actual == expected)) {
    ++g_failures;
    std::cerr << "[FAIL] " << expr_a << " != " << expr_b << " at " << file
              << ":" << line << "\n";
  }
}

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                         \
      std::cerr << "[FAIL] CHECK(" #cond ") at " << __FILE__ << ":"          \
                 << __LINE__ << "\n";                                        \
    }                                                                        \
  } while (0)

#define CHECK_EQ(actual, expected)                                           \
  checkEqImpl(#actual, #expected, (actual), (expected), __FILE__, __LINE__)

struct TestCase {
  const char* name;
  void (*fn)();
};

std::vector<TestCase>& testRegistry() {
  static std::vector<TestCase> registry;
  return registry;
}

#define TEST(name)                                                           \
  static void name();                                                        \
  struct TestRegistrar_##name {                                              \
    TestRegistrar_##name() { testRegistry().push_back({#name, &name}); }     \
  };                                                                         \
  static TestRegistrar_##name test_registrar_##name;                         \
  static void name()

Row kvRow(const std::string& name, std::int64_t value) {
  return Row{stringField(name), intField(value)};
}

const std::string& kvName(const Row& row) { return row[0].asString(); }
std::int64_t kvValue(const Row& row) { return row[1].asInt(); }

Schema kvSchema() {
  Schema schema;
  schema.columns.push_back(ColumnDef{"name", ValueType::String});
  schema.columns.push_back(ColumnDef{"value", ValueType::Int64});
  schema.pk_column = 0;
  return schema;
}

}  // namespace

// ---------------------------------------------------------------------------
// 1) ReadView visibility adjudication and watermark capture
// ---------------------------------------------------------------------------

TEST(readview_visibility_matrix) {
  // Pure unit checks of the InnoDB-style rule.
  ReadView view;
  view.creator_trx_id = 0;
  view.up_limit_id = 5;
  view.low_limit_id = 10;
  view.m_ids = {5, 7};

  CHECK(view.visible(3));    // older than the oldest active trx -> committed
  CHECK(!view.visible(5));   // the oldest active id itself
  CHECK(!view.visible(7));   // another active id
  CHECK(view.visible(6));    // gap inside [up, low): committed before view
  CHECK(view.visible(9));    // just below low_limit_id
  CHECK(!view.visible(10));  // == low_limit_id: allocated after the view
  CHECK(!view.visible(11));  // newer than the view
  CHECK(view.containsActive(7));
  CHECK(!view.containsActive(6));

  ReadView creator_view;
  creator_view.creator_trx_id = 7;
  creator_view.up_limit_id = 5;
  creator_view.low_limit_id = 10;
  creator_view.m_ids = {5, 7};
  CHECK(creator_view.visible(7));  // creator sees its own writes
  CHECK(!creator_view.visible(5));
  CHECK(creator_view.visible(6));

  // Engine-level capture of m_ids / up_limit_id / low_limit_id / low_limit_no.
  Engine engine;
  engine.createTable("t", kvSchema(), {});
  auto tx1 = engine.begin();  // trx id 1
  auto tx2 = engine.begin();  // trx id 2
  auto tx3 = engine.begin();  // trx id 3

  auto snapshot_active = engine.snapshot(0);
  CHECK_EQ(snapshot_active->m_ids.size(), 3U);
  CHECK((snapshot_active->m_ids == std::vector<TrxId>{1, 2, 3}));
  CHECK_EQ(snapshot_active->up_limit_id, 1ULL);
  CHECK_EQ(snapshot_active->low_limit_id, 4ULL);
  CHECK_EQ(snapshot_active->low_limit_no, 1ULL);  // no commit yet
  CHECK(!snapshot_active->visible(1));
  CHECK(!snapshot_active->visible(2));
  CHECK(!snapshot_active->visible(3));
  CHECK(!snapshot_active->visible(4));

  CHECK(tx1->insert("t", 1, kvRow("a", 1)));
  tx1->commit();  // gets trx_no 1; active set becomes {2,3}

  auto snapshot_after_one_commit = engine.snapshot();
  CHECK((snapshot_after_one_commit->m_ids == std::vector<TrxId>{2, 3}));
  CHECK_EQ(snapshot_after_one_commit->up_limit_id, 2ULL);
  CHECK_EQ(snapshot_after_one_commit->low_limit_id, 4ULL);
  CHECK_EQ(snapshot_after_one_commit->low_limit_no, 2ULL);
  CHECK(snapshot_after_one_commit->visible(1));   // committed before oldest active
  CHECK(!snapshot_after_one_commit->visible(2));
  CHECK(!snapshot_after_one_commit->visible(3));

  tx2->rollback();
  tx3->commit();
  auto snapshot_all_done = engine.snapshot();
  CHECK(snapshot_all_done->m_ids.empty());
  CHECK_EQ(snapshot_all_done->up_limit_id, 0ULL);  // no creator, empty set
  CHECK(snapshot_all_done->visible(1));
  CHECK(snapshot_all_done->visible(2));
  CHECK(snapshot_all_done->visible(3));
}

// ---------------------------------------------------------------------------
// 2) Hop-by-hop undo reconstruction (Update + DeleteMark) and Purge cleanup
// ---------------------------------------------------------------------------

TEST(undo_chain_reconstruction_and_purge) {
  EngineConfig config;
  config.records_per_page = 4;
  Engine engine(config);
  engine.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});

  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 1, kvRow("alice", 10)));
    tx->commit();  // pure Insert undo released immediately
  }
  auto view_seed = engine.snapshot();  // low_limit_no == 2, low_limit_id == 2

  {
    auto tx = engine.begin();
    CHECK(tx->update("kv", 1, kvRow("alice", 20)));
    tx->commit();
  }
  {
    auto tx = engine.begin();
    CHECK(tx->update("kv", 1, kvRow("alice", 30)));
    tx->commit();
  }

  auto view_latest = engine.snapshot();
  ResolveResult latest = engine.resolve("kv", 1, *view_latest);
  CHECK(latest.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvValue(latest.row), 30LL);
  CHECK_EQ(latest.hops, 0);
  CHECK(!latest.chain_broken);

  // The seed-era view must walk: v30 --Update--> v20 --Update--> v10.
  ResolveResult old = engine.resolve("kv", 1, *view_seed);
  CHECK(old.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvName(old.row), std::string("alice"));
  CHECK_EQ(kvValue(old.row), 10LL);
  CHECK_EQ(old.hops, 2);
  CHECK(!old.chain_broken);

  std::vector<PrimaryKey> by_name =
      engine.readIndex("kv", "idx_name", stringField("alice"), *view_seed);
  CHECK(by_name == std::vector<PrimaryKey>{1});

  {
    auto tx = engine.begin();
    CHECK(tx->erase("kv", 1));
    tx->commit();
  }

  auto view_after_delete = engine.snapshot();
  ResolveResult deleted = engine.resolve("kv", 1, *view_after_delete);
  CHECK(deleted.status == ResolveStatus::VisibleDeleted);
  CHECK(!engine.readPk("kv", 1, *view_after_delete).has_value());

  // Seed view now crosses DeleteMark plus both Update undos: 3 hops back to v10.
  ResolveResult older = engine.resolve("kv", 1, *view_seed);
  CHECK(older.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvValue(older.row), 10LL);
  CHECK_EQ(kvName(older.row), std::string("alice"));
  CHECK_EQ(older.hops, 3);
  CHECK(!older.chain_broken);

  // With the seed view still alive, its low_limit_no (2) blocks every history
  // node (trx_no 2,3,4): Purge must not reclaim anything.
  PurgeWatermark watermark = engine.watermark();
  CHECK(watermark.has_active_views);
  CHECK_EQ(watermark.trx_no_limit, view_seed->low_limit_no);
  PurgeResult blocked = engine.purge();
  CHECK_EQ(blocked.history_nodes_purged, 0ULL);
  CHECK_EQ(engine.stats().history_nodes_purged, 0ULL);
  CHECK(engine.undoSpace().recordCount() >= 3U);
  ResolveResult still_old = engine.resolve("kv", 1, *view_seed);
  CHECK_EQ(kvValue(still_old.row), 10LL);
  CHECK(engine.integrityCheck().ok);

  // Close every snapshot; Purge drains the history list in trx_no order and
  // physically removes the delete-marked record plus its index entry.
  view_seed.reset();
  view_latest.reset();
  view_after_delete.reset();

  PurgeResult purged = engine.purge();
  CHECK_EQ(purged.history_nodes_purged, 3ULL);
  CHECK_EQ(purged.clustered_records_removed, 1ULL);
  CHECK(purged.secondary_entries_removed >= 1ULL);
  CHECK(purged.undo_pages_recycled >= 1ULL);
  CHECK_EQ(engine.stats().clustered_records_removed, 1ULL);
  CHECK(engine.integrityCheck().ok);
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);

  auto view_final = engine.snapshot();
  CHECK(!engine.readPk("kv", 1, *view_final).has_value());
  CHECK(engine
            .readIndex("kv", "idx_name", stringField("alice"), *view_final)
            .empty());
}

// ---------------------------------------------------------------------------
// 3) Long-lived ReadView (long transaction) blocks Purge and keeps the chain
// ---------------------------------------------------------------------------

TEST(long_transaction_blocks_purge_history_kept_alive) {
  EngineConfig config;
  config.records_per_page = 2;  // force several undo pages
  Engine engine(config);
  engine.createTable("kv", kvSchema(), {});

  {
    auto seed = engine.begin();
    CHECK(seed->insert("kv", 1, kvRow("seed", 0)));
    seed->commit();  // trx_no 1; insert undo released
  }

  auto long_tx = engine.begin();  // trx id 2, stays open
  auto long_view = engine.snapshot(long_tx->id());
  CHECK_EQ(long_view->creator_trx_id, 2ULL);
  CHECK_EQ(long_view->low_limit_no, 2ULL);
  CHECK(long_view->m_ids == std::vector<TrxId>{2});

  for (std::int64_t value = 1; value <= 6; ++value) {
    auto tx = engine.begin();
    CHECK(tx->update("kv", 1, kvRow("step", value)));
    tx->commit();  // trx_no 2..7, each one Update history node
  }
  CHECK_EQ(engine.stats().history_nodes_added, 6ULL);

  PurgeResult aggregate;
  for (int round = 0; round < 3; ++round) {
    PurgeResult result = engine.purge();
    aggregate.history_nodes_purged += result.history_nodes_purged;
    aggregate.undo_pages_recycled += result.undo_pages_recycled;
  }
  CHECK_EQ(aggregate.history_nodes_purged, 0ULL);
  CHECK_EQ(engine.watermark().trx_no_limit, long_view->low_limit_no);
  CHECK_EQ(engine.undoSpace().recordCount(), 6U);  // all update undos retained
  CHECK(engine.undoSpace().pageCount() >= 3U);      // cap 2 records/page

  ResolveResult historical = engine.resolve("kv", 1, *long_view);
  CHECK(historical.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvValue(historical.row), 0LL);  // seed version reconstructed
  CHECK_EQ(kvName(historical.row), std::string("seed"));
  CHECK_EQ(historical.hops, 6);
  CHECK(!historical.chain_broken);
  CHECK(engine.integrityCheck().ok);

  auto fresh_view = engine.snapshot();
  auto fresh_row = engine.readPk("kv", 1, *fresh_view);
  CHECK(fresh_row.has_value());
  CHECK_EQ(kvValue(*fresh_row), 6LL);

  // The long transaction closes its view and ends; Purge can now reclaim all.
  long_view.reset();
  long_tx->rollback();

  PurgeResult final_purge = engine.purge();
  CHECK_EQ(final_purge.history_nodes_purged, 6ULL);
  CHECK_EQ(final_purge.clustered_records_removed, 0ULL);  // updates, no delete
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);
  CHECK(engine.integrityCheck().ok);

  auto after = engine.snapshot();
  auto row = engine.readPk("kv", 1, *after);
  CHECK(row.has_value());
  CHECK_EQ(kvValue(*row), 6LL);
}

// ---------------------------------------------------------------------------
// 4) Delete then re-insert the same PK: Purge guard must not erase the new row
// ---------------------------------------------------------------------------

TEST(delete_then_reinsert_same_pk_guard) {
  Engine engine(EngineConfig{4});
  engine.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});

  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 1, kvRow("old-name", 1)));
    tx->commit();
  }
  auto old_view = engine.snapshot();  // sees the pre-delete world

  {
    auto tx = engine.begin();
    CHECK(tx->erase("kv", 1));
    tx->commit();  // DeleteMark history node trx_no 2
  }
  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 1, kvRow("new-name", 2)));
    tx->commit();  // bridging Insert undo -> history node trx_no 3
  }

  // While old_view is open, the delete node is below neither watermark.
  PurgeResult blocked = engine.purge();
  CHECK_EQ(blocked.history_nodes_purged, 0ULL);

  // Old snapshot reconstructs old-name/1 through bridge + DeleteMark.
  ResolveResult old_row = engine.resolve("kv", 1, *old_view);
  CHECK(old_row.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvName(old_row.row), std::string("old-name"));
  CHECK_EQ(kvValue(old_row.row), 1LL);
  CHECK_EQ(old_row.hops, 2);
  CHECK(!old_row.chain_broken);

  auto fresh = engine.snapshot();
  ResolveResult new_row = engine.resolve("kv", 1, *fresh);
  CHECK(new_row.status == ResolveStatus::VisibleLive);
  CHECK_EQ(kvName(new_row.row), std::string("new-name"));
  CHECK_EQ(kvValue(new_row.row), 2LL);
  CHECK(engine.readIndex("kv", "idx_name", stringField("new-name"), *fresh) ==
        std::vector<PrimaryKey>{1});
  // The stale "old-name" index entry is filtered by snapshot row verification.
  CHECK(engine.readIndex("kv", "idx_name", stringField("old-name"), *fresh)
            .empty());
  CHECK(engine.integrityCheck().ok);

  old_view.reset();
  PurgeResult purged = engine.purge();
  CHECK_EQ(purged.history_nodes_purged, 2ULL);
  CHECK_EQ(purged.reinsert_guard_skips, 1ULL);
  CHECK_EQ(purged.clustered_records_removed, 0ULL);  // new row protected
  CHECK(purged.secondary_entries_removed >= 1ULL);  // stale old index entry
  CHECK_EQ(engine.stats().reinsert_guard_skips, 1ULL);
  CHECK(engine.integrityCheck().ok);
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);

  auto after = engine.snapshot();
  std::optional<Row> survived = engine.readPk("kv", 1, *after);
  CHECK(survived.has_value());
  CHECK_EQ(kvName(*survived), std::string("new-name"));
  CHECK_EQ(kvValue(*survived), 2LL);
  CHECK(engine.readIndex("kv", "idx_name", stringField("new-name"), *after) ==
        std::vector<PrimaryKey>{1});
  CHECK(engine.readIndex("kv", "idx_name", stringField("old-name"), *after)
            .empty());

  // A second delete+reinsert cycle after Purge works end to end.
  fresh.reset();
  after.reset();

  {
    auto tx = engine.begin();
    CHECK(tx->erase("kv", 1));
    tx->commit();
  }
  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 1, kvRow("final-name", 3)));
    tx->commit();
  }
  PurgeResult second = engine.purge();
  CHECK_EQ(second.reinsert_guard_skips, 1ULL);
  CHECK_EQ(second.clustered_records_removed, 0ULL);
  auto final_view = engine.snapshot();
  auto final_row = engine.readPk("kv", 1, *final_view);
  CHECK(final_row.has_value());
  CHECK_EQ(kvName(*final_row), std::string("final-name"));
  CHECK_EQ(kvValue(*final_row), 3LL);
  CHECK(engine.integrityCheck().ok);
}

// Plain delete without reinsert is physically removed by Purge.
TEST(delete_without_reinsert_physically_removed) {
  Engine engine(EngineConfig{2});
  engine.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});
  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 7, kvRow("gone", 9)));
    tx->commit();
  }
  {
    auto tx = engine.begin();
    CHECK(tx->erase("kv", 7));
    tx->commit();
  }
  PurgeResult result = engine.purge();
  CHECK_EQ(result.clustered_records_removed, 1ULL);
  CHECK(result.secondary_entries_removed >= 1ULL);
  CHECK_EQ(engine.stats().clustered_records_removed, 1ULL);
  auto view = engine.snapshot();
  CHECK(!engine.readPk("kv", 7, *view).has_value());
  CHECK(engine.readIndex("kv", "idx_name", stringField("gone"), *view).empty());
  CHECK(engine.integrityCheck().ok);
}

// ---------------------------------------------------------------------------
// 5) Nested savepoints roll back suffix segments and release undo pages
// ---------------------------------------------------------------------------

TEST(nested_savepoint_rollback_releases_undo_segments) {
  Engine engine(EngineConfig{2});  // 2 records per page
  engine.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});

  auto tx = engine.begin();
  CHECK(tx->insert("kv", 1, kvRow("v0", 0)));  // record A -> page 1 slot 0
  Transaction::Savepoint sp1 = tx->savepoint("sp1");
  CHECK_EQ(sp1.op_count, 1U);
  CHECK(tx->update("kv", 1, kvRow("a1", 1)));  // B -> page 1 slot 1 (full)
  CHECK(tx->update("kv", 1, kvRow("a2", 2)));  // C -> page 2 slot 0
  Transaction::Savepoint sp2 = tx->savepoint("sp2");
  CHECK_EQ(sp2.op_count, 3U);
  CHECK(tx->update("kv", 1, kvRow("a3", 3)));  // D -> page 2 slot 1 (full)
  CHECK(tx->update("kv", 1, kvRow("a4", 4)));  // E -> page 3 slot 0

  std::optional<Row> current = tx->read("kv", 1);
  CHECK(current.has_value());
  CHECK_EQ(kvValue(*current), 4LL);

  tx->rollbackTo(sp2);  // undo E then D
  current = tx->read("kv", 1);
  CHECK_EQ(kvName(*current), std::string("a2"));
  CHECK_EQ(kvValue(*current), 2LL);
  // Page 3 held only E and was recycled; page 2 keeps C.
  CHECK_EQ(engine.undoSpace().pageCount(), 2U);

  auto self_view = engine.snapshot(tx->id());
  CHECK(engine.readIndex("kv", "idx_name", stringField("a2"), *self_view) ==
        std::vector<PrimaryKey>{1});
  CHECK(engine.readIndex("kv", "idx_name", stringField("a4"), *self_view)
            .empty());
  CHECK(engine.integrityCheck().ok);

  tx->rollbackTo("sp1");  // undo C then B; pages 2 and the freed slot of page 1
  current = tx->read("kv", 1);
  CHECK_EQ(kvName(*current), std::string("v0"));
  CHECK_EQ(kvValue(*current), 0LL);
  CHECK_EQ(engine.undoSpace().pageCount(), 1U);  // only insert record A remains
  CHECK(engine.integrityCheck().ok);

  tx->commit();  // pure Insert undo released -> last page recycled
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);
  CHECK(engine.stats().insert_undos_released >= 1ULL);
  CHECK(engine.integrityCheck().ok);

  auto view = engine.snapshot();
  auto row = engine.readPk("kv", 1, *view);
  CHECK(row.has_value());
  CHECK_EQ(kvName(*row), std::string("v0"));
  CHECK_EQ(kvValue(*row), 0LL);
  CHECK(engine.readIndex("kv", "idx_name", stringField("v0"), *view) ==
        std::vector<PrimaryKey>{1});

  // Page ids are never reused: a fresh transaction works on new pages.
  auto next = engine.begin();
  CHECK(next->update("kv", 1, kvRow("v1", 100)));
  next->commit();
  auto view2 = engine.snapshot();
  CHECK_EQ(kvValue(*engine.readPk("kv", 1, *view2)), 100LL);
  CHECK(engine.integrityCheck().ok);
}

// Full rollback of a multi-page transaction restores state and reclaims pages.
TEST(full_rollback_reclaims_multipage_undo) {
  Engine engine(EngineConfig{2});
  engine.createTable("kv", kvSchema(), {});

  // Rollback of a pure insert with many undo records? One insert = one record;
  // build a long update chain on one key then roll the whole transaction.
  {
    auto seed = engine.begin();
    CHECK(seed->insert("kv", 5, kvRow("base", 0)));
    seed->commit();
  }
  {
    auto tx = engine.begin();
    CHECK(tx->update("kv", 5, kvRow("u1", 1)));
    for (std::int64_t i = 2; i <= 7; ++i) {
      CHECK(tx->update("kv", 5, kvRow("u" + std::to_string(i), i)));
    }
    CHECK(engine.undoSpace().pageCount() >= 3U);
    tx->rollback();
  }
  CHECK_EQ(engine.stats().transactions_rolled_back, 1ULL);
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);
  CHECK_EQ(engine.undoSpace().recordCount(), 0U);
  CHECK(engine.integrityCheck().ok);

  auto view = engine.snapshot();
  auto row = engine.readPk("kv", 5, *view);
  CHECK(row.has_value());
  CHECK_EQ(kvName(*row), std::string("base"));
  CHECK_EQ(kvValue(*row), 0LL);

  // Rollback of a delete restores the row and its index entry.
  Engine engine2(EngineConfig{4});
  engine2.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});
  {
    auto tx = engine2.begin();
    CHECK(tx->insert("kv", 9, kvRow("keep", 1)));
    tx->commit();
  }
  {
    auto tx = engine2.begin();
    CHECK(tx->erase("kv", 9));
    // Delete-mark keeps the row image in the head until rollback/purge.
    std::optional<Row> marked_head = tx->read("kv", 9);
    CHECK(marked_head.has_value());
    tx->rollback();
  }
  auto restored = engine2.snapshot();
  auto restored_row = engine2.readPk("kv", 9, *restored);
  CHECK(restored_row.has_value());
  CHECK_EQ(kvName(*restored_row), std::string("keep"));
  CHECK(engine2.readIndex("kv", "idx_name", stringField("keep"), *restored) ==
        std::vector<PrimaryKey>{9});
  CHECK(engine2.integrityCheck().ok);
}

// ---------------------------------------------------------------------------
// 6) Oldest-view watermark advances as views close
// ---------------------------------------------------------------------------

TEST(oldest_view_watermark_advances) {
  Engine engine(EngineConfig{8});
  engine.createTable("kv", kvSchema(), {});
  {
    auto tx = engine.begin();
    CHECK(tx->insert("kv", 1, kvRow("a", 1)));
    tx->commit();
  }
  auto old_view = engine.snapshot();  // low_limit_no == 2
  {
    auto tx = engine.begin();
    CHECK(tx->update("kv", 1, kvRow("b", 2)));
    tx->commit();  // trx_no 2
  }
  auto new_view = engine.snapshot();  // low_limit_no == 3

  PurgeWatermark wm = engine.watermark();
  CHECK(wm.has_active_views);
  CHECK_EQ(wm.active_views, 2U);
  CHECK_EQ(wm.trx_no_limit, 2ULL);  // oldest view dominates
  PurgeResult p1 = engine.purge();
  CHECK_EQ(p1.history_nodes_purged, 0ULL);  // trx_no 2 is not < 2

  old_view.reset();
  PurgeWatermark wm2 = engine.watermark();
  CHECK_EQ(wm2.active_views, 1U);
  CHECK_EQ(wm2.trx_no_limit, 3ULL);  // remaining newer view
  PurgeResult p2 = engine.purge();
  CHECK_EQ(p2.history_nodes_purged, 1ULL);  // trx_no 2 < 3
  CHECK(engine.integrityCheck().ok);

  new_view.reset();
  PurgeResult p3 = engine.purge();  // nothing left
  CHECK_EQ(p3.history_nodes_purged, 0ULL);
}

// ---------------------------------------------------------------------------
// 7) Multi-threaded concurrent snapshots + read/write + background Purge
// ---------------------------------------------------------------------------

TEST(concurrent_snapshot_read_write_consistency) {
  constexpr int kAccounts = 8;
  constexpr std::int64_t kInitialBalance = 1000;
  constexpr int kWriterThreads = 4;
  constexpr int kReaderThreads = 4;
  constexpr int kTransfersPerWriter = 250;

  Engine engine(EngineConfig{16});
  Schema account_schema;
  account_schema.columns.push_back(ColumnDef{"balance", ValueType::Int64});
  engine.createTable("account", account_schema, {});

  {
    auto seed = engine.begin();
    for (int account = 1; account <= kAccounts; ++account) {
      CHECK(seed->insert("account", static_cast<PrimaryKey>(account),
                         Row{intField(kInitialBalance)}));
    }
    seed->commit();
  }

  // One snapshot held for the entire workload: its view of every account must
  // remain the seed state even though writers and Purge run concurrently.
  ReadViewPtr long_view = engine.snapshot();

  std::atomic<bool> start{false};
  std::atomic<bool> stop_long_reader{false};
  std::atomic<bool> stop_purger{false};
  std::atomic<int> violations{0};
  std::atomic<int> writer_errors{0};
  std::atomic<std::uint64_t> snapshots_opened{0};
  std::mutex error_mutex;
  std::vector<std::string> error_messages;

  auto report_error = [&](const std::string& message) {
    violations.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> guard(error_mutex);
    if (error_messages.size() < 20) {
      error_messages.push_back(message);
    }
  };

  std::thread long_reader([&] {
    while (!start.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    while (!stop_long_reader.load(std::memory_order_acquire)) {
      for (int account = 1; account <= kAccounts; ++account) {
        ResolveResult result =
            engine.resolve("account", static_cast<PrimaryKey>(account),
                           *long_view);
        if (result.status != ResolveStatus::VisibleLive || result.row.empty() ||
            result.row[0].asInt() != kInitialBalance) {
          report_error("long-lived snapshot account " +
                       std::to_string(account) + " observed drifting value");
        }
      }
      std::this_thread::sleep_for(std::chrono::microseconds(300));
    }
  });

  std::vector<std::thread> readers;
  readers.reserve(kReaderThreads);
  for (int reader_id = 0; reader_id < kReaderThreads; ++reader_id) {
    readers.emplace_back([&, reader_id] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int iteration = 0; iteration < 300; ++iteration) {
        ReadViewPtr view = engine.snapshot();
        snapshots_opened.fetch_add(1, std::memory_order_relaxed);

        std::int64_t total = 0;
        std::vector<std::int64_t> observed(
            static_cast<std::size_t>(kAccounts) + 1, 0);
        for (int account = 1; account <= kAccounts; ++account) {
          std::optional<Row> row =
              engine.readPk("account", static_cast<PrimaryKey>(account), *view);
          if (!row.has_value() || row->empty()) {
            report_error("reader " + std::to_string(reader_id) +
                         " missing account " + std::to_string(account));
            return;
          }
          observed[static_cast<std::size_t>(account)] = (*row)[0].asInt();
          total += (*row)[0].asInt();
        }
        // Atomic transfer invariant: every snapshot sees either both sides of
        // a transfer or neither, so the global balance is conserved.
        if (total != static_cast<std::int64_t>(kAccounts) * kInitialBalance) {
          report_error("reader " + std::to_string(reader_id) +
                       " conservation violated, total=" + std::to_string(total));
        }
        // Repeated reads inside the same snapshot must be identical.
        for (int repeat = 0; repeat < 2; ++repeat) {
          for (int account = 1; account <= kAccounts; ++account) {
            std::optional<Row> row = engine.readPk(
                "account", static_cast<PrimaryKey>(account), *view);
            if (!row.has_value() ||
                (*row)[0].asInt() !=
                    observed[static_cast<std::size_t>(account)]) {
              report_error("reader " + std::to_string(reader_id) +
                           " snapshot not stable at account " +
                           std::to_string(account));
              return;
            }
          }
        }
      }
    });
  }

  std::vector<std::thread> writers;
  writers.reserve(kWriterThreads);
  for (int writer_id = 0; writer_id < kWriterThreads; ++writer_id) {
    writers.emplace_back([&, writer_id] {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (int iteration = 0; iteration < kTransfersPerWriter; ++iteration) {
        int source = 1 + (iteration * 5 + writer_id * 3) % kAccounts;
        int target = 1 + (iteration * 7 + writer_id * 5 + 1) % kAccounts;
        if (source == target) {
          target = (target % kAccounts) + 1;
        }
        if (source > target) {
          std::swap(source, target);  // global ascending lock ordering
        }
        const std::int64_t amount =
            1 + static_cast<std::int64_t>((iteration + writer_id) % 20);

        auto tx = engine.begin();
        std::optional<Row> source_row =
            tx->lockRead("account", static_cast<PrimaryKey>(source));
        if (!source_row.has_value()) {
          writer_errors.fetch_add(1, std::memory_order_relaxed);
          tx->rollback();
          continue;
        }
        const std::int64_t source_balance = (*source_row)[0].asInt();
        if (source_balance < amount) {
          tx->rollback();  // insufficient funds: skip this transfer
          continue;
        }
        std::optional<Row> target_row =
            tx->lockRead("account", static_cast<PrimaryKey>(target));
        if (!target_row.has_value()) {
          writer_errors.fetch_add(1, std::memory_order_relaxed);
          tx->rollback();
          continue;
        }
        const std::int64_t target_balance = (*target_row)[0].asInt();

        Row new_source{intField(source_balance - amount)};
        Row new_target{intField(target_balance + amount)};
        if (!tx->update("account", static_cast<PrimaryKey>(source),
                        std::move(new_source)) ||
            !tx->update("account", static_cast<PrimaryKey>(target),
                        std::move(new_target))) {
          writer_errors.fetch_add(1, std::memory_order_relaxed);
          tx->rollback();
          continue;
        }
        tx->commit();
      }
    });
  }

  std::thread purger([&] {
    while (!stop_purger.load(std::memory_order_acquire)) {
      PurgeResult result = engine.purge();
      (void)result;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  start.store(true, std::memory_order_release);

  for (std::thread& writer : writers) {
    writer.join();
  }
  stop_long_reader.store(true, std::memory_order_release);
  long_reader.join();
  for (std::thread& reader : readers) {
    reader.join();
  }
  stop_purger.store(true, std::memory_order_release);
  purger.join();

  long_view.reset();
  PurgeResult final_purge = engine.purge();
  IntegrityReport integrity = engine.integrityCheck();

  std::cout << "  concurrency: snapshots=" << snapshots_opened.load()
            << " violations=" << violations.load()
            << " writer_errors=" << writer_errors.load()
            << " final_purged_nodes=" << final_purge.history_nodes_purged
            << " history_added=" << engine.stats().history_nodes_added << "\n";
  for (const std::string& message : error_messages) {
    std::cerr << "  concurrency error: " << message << "\n";
  }
  for (const std::string& error : integrity.errors) {
    std::cerr << "  integrity error: " << error << "\n";
  }

  CHECK_EQ(violations.load(), 0);
  CHECK_EQ(writer_errors.load(), 0);
  CHECK(integrity.ok);
  CHECK(final_purge.history_nodes_purged > 0ULL);

  auto final_view = engine.snapshot();
  std::int64_t final_total = 0;
  for (int account = 1; account <= kAccounts; ++account) {
    std::optional<Row> row =
        engine.readPk("account", static_cast<PrimaryKey>(account), *final_view);
    CHECK(row.has_value());
    const std::int64_t balance = (*row)[0].asInt();
    CHECK(balance >= 0);
    final_total += balance;
  }
  CHECK_EQ(final_total,
           static_cast<std::int64_t>(kAccounts) * kInitialBalance);
  CHECK_EQ(engine.undoSpace().pageCount(), 0U);
}

// ---------------------------------------------------------------------------
// 8) Optional background PurgeDaemon thread drives reclaim concurrently
// ---------------------------------------------------------------------------

TEST(background_purge_daemon_thread) {
  Engine engine(EngineConfig{4});
  engine.createTable("kv", kvSchema(), {IndexSpec{"idx_name", 0}});

  PurgeDaemon daemon(engine, std::chrono::milliseconds(1));
  daemon.start();
  CHECK(daemon.running());

  // Unique-key inserts, with periodic delete of the just-inserted key.
  for (int i = 0; i < 120; ++i) {
    const PrimaryKey pk = static_cast<PrimaryKey>(i + 1);
    {
      auto tx = engine.begin();
      CHECK(tx->insert("kv", pk, kvRow("row-" + std::to_string(i), i)));
      tx->commit();
    }
    if (i % 4 == 0) {
      auto tx = engine.begin();
      CHECK(tx->erase("kv", pk));
      tx->commit();
    }
  }

  // Repeated delete + same-PK reinsert on a hot key; the daemon may purge the
  // delete node before or after the reinsert, both paths must stay correct.
  {
    auto seed = engine.begin();
    CHECK(seed->insert("kv", 999, kvRow("hot-init", 0)));
    seed->commit();
  }
  for (int cycle = 0; cycle < 40; ++cycle) {
    {
      auto tx = engine.begin();
      CHECK(tx->erase("kv", 999));
      tx->commit();
    }
    {
      auto tx = engine.begin();
      CHECK(tx->insert("kv", 999,
                       kvRow("hot-reborn-" + std::to_string(cycle),
                             static_cast<std::int64_t>(cycle + 1000))));
      tx->commit();
    }
  }

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  daemon.stop();
  CHECK(!daemon.running());
  CHECK(daemon.runs() > 0U);

  IntegrityReport running_report = engine.integrityCheck();
  CHECK(running_report.ok);
  for (const std::string& error : running_report.errors) {
    std::cerr << "daemon integrity error: " << error << "\n";
  }

  PurgeResult final_purge = engine.purge();
  CHECK(engine.integrityCheck().ok);

  // The last reinserted hot row must survive all concurrent purge cycles.
  auto view = engine.snapshot();
  std::optional<Row> hot = engine.readPk("kv", 999, *view);
  CHECK(hot.has_value());
  CHECK_EQ(kvName(*hot), std::string("hot-reborn-39"));
  CHECK_EQ(kvValue(*hot), 1039LL);
  (void)final_purge;
}

int main() {
  std::cout << "MVCC undo-chain / Purge test suite\n";
  for (const TestCase& test_case : testRegistry()) {
    std::cout << "[RUN ] " << test_case.name << '\n';
    test_case.fn();
    std::cout << "[ OK ] " << test_case.name << " (cumulative checks="
              << g_checks << ", failures=" << g_failures << ")\n";
  }
  std::cout << "\n========================================\n";
  std::cout << "Total checks: " << g_checks << ", failures: " << g_failures
            << "\n";
  return g_failures == 0 ? 0 : 1;
}
