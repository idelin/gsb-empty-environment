#include "mvcc/mvcc.hpp"

#include <atomic>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace mvcc;

namespace {

int g_failures = 0;
int g_checks = 0;

#define MVCC_CHECK(condition)                                                  \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(condition)) {                                                        \
      std::cerr << "CHECK failed: " #condition << " at " << __FILE__ << ':'   \
                << __LINE__ << '\n';                                           \
      ++g_failures;                                                           \
    }                                                                          \
  } while (0)

#define MVCC_CHECK_EQ(lhs, rhs)                                                \
  do {                                                                         \
    ++g_checks;                                                                \
    auto mvcc_check_lhs = (lhs);                                               \
    auto mvcc_check_rhs = (rhs);                                               \
    if (!(mvcc_check_lhs == mvcc_check_rhs)) {                                 \
      std::cerr << "CHECK_EQ failed: " #lhs " == " #rhs " ("                  \
                << mvcc_check_lhs << " != " << mvcc_check_rhs << ") at "      \
                << __FILE__ << ':' << __LINE__ << '\n';                        \
      ++g_failures;                                                           \
    }                                                                          \
  } while (0)

#define MVCC_CHECK_THROWS_AS(expression, exception_type)                       \
  do {                                                                         \
    ++g_checks;                                                                \
    bool mvcc_threw = false;                                                   \
    try {                                                                      \
      (void)(expression);                                                      \
    } catch (const exception_type&) {                                          \
      mvcc_threw = true;                                                      \
    } catch (const std::exception& error) {                                    \
      std::cerr << "Expected " #exception_type " but got "                    \
                << error.what() << " at " << __FILE__ << ':' << __LINE__       \
                << '\n';                                                       \
    }                                                                          \
    if (!mvcc_threw) {                                                         \
      std::cerr << "Expected exception " #exception_type " at "               \
                << __FILE__ << ':' << __LINE__ << '\n';                        \
      ++g_failures;                                                           \
    }                                                                          \
  } while (0)

const Row* find_row(const std::vector<Row>& rows, std::uint64_t row_id) {
  for (const Row& row : rows) {
    if (row.row_id == row_id) {
      return &row;
    }
  }
  return nullptr;
}

bool row_has_value(const std::vector<Row>& rows, std::uint64_t row_id,
                   const std::string& expected) {
  const Row* row = find_row(rows, row_id);
  return row != nullptr && row->values.size() == 1 &&
         row->values.front() == expected;
}

void test_xid_core_and_wrap_boundary() {
  MVCC_CHECK_EQ(InvalidXid, Xid{0});
  MVCC_CHECK_EQ(BootstrapXid, Xid{1});
  MVCC_CHECK_EQ(FrozenXid, Xid{2});
  MVCC_CHECK_EQ(FirstNormalXid, Xid{3});

  MVCC_CHECK(xid_precedes(BootstrapXid, FrozenXid));
  MVCC_CHECK(xid_precedes(FrozenXid, FirstNormalXid));
  MVCC_CHECK(xid_precedes(MaxXid, FirstNormalXid));
  MVCC_CHECK(!xid_precedes(FirstNormalXid, MaxXid));
  MVCC_CHECK_EQ(xid_forward_distance(MaxXid, FirstNormalXid),
                std::uint32_t{4});
  MVCC_CHECK_EQ(advance_allocation_xid(MaxXid), FirstNormalXid);
  MVCC_CHECK_EQ(advance_allocation_xid(FrozenXid), FirstNormalXid);

  XidAllocator allocator(MaxXid, MaxXid - std::uint32_t{10});
  MVCC_CHECK_EQ(allocator.peek_next_xid(), MaxXid);
  MVCC_CHECK_EQ(allocator.allocate(), MaxXid);
  MVCC_CHECK_EQ(allocator.peek_next_xid(), FirstNormalXid);
  MVCC_CHECK_EQ(allocator.allocate(), FirstNormalXid);
  MVCC_CHECK_EQ(allocator.allocate(), std::uint32_t{4});
  MVCC_CHECK_EQ(allocator.allocated_count(), std::uint64_t{3});

  const Xid critical_candidate =
      FirstNormalXid + kXidRedLineAge;  // 2^31 - 1 forward age.
  XidAllocator guarded(FirstNormalXid, FirstNormalXid);
  guarded.set_next_xid(critical_candidate);
  MVCC_CHECK_EQ(guarded.current_unfrozen_age(), kXidRedLineAge);
  MVCC_CHECK(guarded.current_wrap_risk() == WrapRiskLevel::Critical);

  const XidAllocationOutcome blocked = guarded.try_allocate();
  MVCC_CHECK(blocked.error == XidAllocationError::WrapGuard);
  MVCC_CHECK_EQ(guarded.peek_next_xid(), critical_candidate);
  MVCC_CHECK_THROWS_AS(guarded.allocate(), XidWrapError);

  guarded.set_relfrozen_xid(critical_candidate);
  MVCC_CHECK_EQ(guarded.current_unfrozen_age(), std::uint32_t{0});
  MVCC_CHECK_EQ(guarded.allocate(), critical_candidate);
  MVCC_CHECK(xid_wrap_risk(kXidRedLineAge - 100U) ==
            WrapRiskLevel::Warning);
}

void test_pure_mvcc_rules() {
  MapTransactionResolver resolver;
  resolver.set_state(5, XactState::Committed);
  resolver.set_root(5, 5);
  resolver.set_state(10, XactState::Active);
  resolver.set_root(10, 10);
  resolver.set_state(11, XactState::Committed);
  resolver.set_root(11, 11);
  resolver.set_state(12, XactState::Aborted);
  resolver.set_root(12, 12);
  resolver.set_state(13, XactState::Aborted);
  resolver.set_root(13, 10);
  resolver.set_state(14, XactState::Committed);
  resolver.set_root(14, 14);

  Snapshot self_snapshot;
  self_snapshot.xmin = 10;
  self_snapshot.xmax = 100;
  self_snapshot.add_active_xid(10);

  TupleHeader self_insert;
  self_insert.xmin = 10;
  self_insert.cid = 0;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(self_insert, self_snapshot, resolver, 0,
                                    10));

  TupleHeader future_command = self_insert;
  future_command.cid = 2;
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(future_command, self_snapshot, resolver,
                                    1, 10));

  TupleHeader self_delete = self_insert;
  self_delete.xmax = 10;
  self_delete.xmax_cid = 1;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(self_delete, self_snapshot, resolver, 0,
                                    10));
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(self_delete, self_snapshot, resolver, 1,
                                     10));
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(self_delete, self_snapshot, resolver, 2,
                                     10));

  TupleHeader rolled_back_self_delete = self_insert;
  rolled_back_self_delete.xmax = 13;
  rolled_back_self_delete.xmax_cid = 1;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(rolled_back_self_delete, self_snapshot,
                                    resolver, 1, 10));

  Snapshot external_snapshot;
  external_snapshot.xmin = 5;
  external_snapshot.xmax = 20;
  TupleHeader committed_old;
  committed_old.xmin = 5;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(committed_old, external_snapshot,
                                    resolver));

  Snapshot active_xmin_snapshot;
  active_xmin_snapshot.xmin = 10;
  active_xmin_snapshot.xmax = 100;
  active_xmin_snapshot.add_active_xid(11);
  TupleHeader committed_xmin = committed_old;
  committed_xmin.xmin = 11;
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(committed_xmin, active_xmin_snapshot,
                                     resolver));

  TupleHeader aborted_xmin;
  aborted_xmin.xmin = 12;
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(aborted_xmin, external_snapshot,
                                     resolver));

  TupleHeader aborted_xmax;
  aborted_xmax.xmin = 11;
  aborted_xmax.xmax = 12;
  aborted_xmax.xmax_cid = 1;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(aborted_xmax, external_snapshot,
                                    resolver));

  Snapshot deletion_active_snapshot;
  deletion_active_snapshot.xmin = 10;
  deletion_active_snapshot.xmax = 100;
  deletion_active_snapshot.add_active_xid(10);
  TupleHeader active_xmax_delete;
  active_xmax_delete.xmin = 11;
  active_xmax_delete.xmax = 10;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(active_xmax_delete,
                                    deletion_active_snapshot, resolver));

  Snapshot committed_deletion_snapshot;
  committed_deletion_snapshot.xmin = 12;
  committed_deletion_snapshot.xmax = 20;
  TupleHeader committed_delete;
  committed_delete.xmin = 5;
  committed_delete.xmax = 14;
  MVCC_CHECK(!HeapTupleSatisfiesMVCC(committed_delete,
                                     committed_deletion_snapshot, resolver));

  Snapshot cutoff_snapshot;
  cutoff_snapshot.xmin = 5;
  cutoff_snapshot.xmax = 14;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(committed_delete, cutoff_snapshot,
                                    resolver));

  TupleHeader frozen_tuple;
  frozen_tuple.xmin = FrozenXid;
  frozen_tuple.hints = TupleHint::Frozen;
  MVCC_CHECK(HeapTupleSatisfiesMVCC(frozen_tuple, cutoff_snapshot, resolver));
}

void test_nested_savepoints() {
  MVCCEngine engine;
  Transaction transaction = engine.begin();
  MVCC_CHECK_EQ(transaction.xid(), FirstNormalXid);

  const std::uint64_t base_row = engine.insert(transaction, {"base"});
  engine.savepoint(transaction, "sp1");
  const std::uint64_t outer_write_row =
      engine.insert(transaction, {"sp1-write"});

  engine.savepoint(transaction, "sp2");
  const std::uint64_t inner_write_row =
      engine.insert(transaction, {"sp2-write"});

  engine.rollback_to_savepoint(transaction, "sp2");
  std::vector<Row> after_inner_rollback = engine.scan(transaction);
  MVCC_CHECK(find_row(after_inner_rollback, base_row) != nullptr);
  MVCC_CHECK(find_row(after_inner_rollback, outer_write_row) != nullptr);
  MVCC_CHECK(find_row(after_inner_rollback, inner_write_row) == nullptr);

  const std::uint64_t after_inner_row =
      engine.insert(transaction, {"after-inner-rollback"});

  engine.rollback_to_savepoint(transaction, "sp1");
  std::vector<Row> after_outer_rollback = engine.scan(transaction);
  MVCC_CHECK(find_row(after_outer_rollback, base_row) != nullptr);
  MVCC_CHECK(find_row(after_outer_rollback, outer_write_row) == nullptr);
  MVCC_CHECK(find_row(after_outer_rollback, inner_write_row) == nullptr);
  MVCC_CHECK(find_row(after_outer_rollback, after_inner_row) == nullptr);

  const std::uint64_t after_outer_row =
      engine.insert(transaction, {"after-outer-rollback"});
  engine.release_savepoint(transaction, "sp1");
  engine.commit(transaction);

  const std::vector<Row> committed_rows = engine.scan(engine.snapshot());
  MVCC_CHECK_EQ(committed_rows.size(), std::size_t{2});
  MVCC_CHECK(find_row(committed_rows, base_row) != nullptr);
  MVCC_CHECK(find_row(committed_rows, after_outer_row) != nullptr);
  MVCC_CHECK(find_row(committed_rows, outer_write_row) == nullptr);
  MVCC_CHECK(find_row(committed_rows, inner_write_row) == nullptr);
  MVCC_CHECK(find_row(committed_rows, after_inner_row) == nullptr);

  MVCC_CHECK(engine.tuple_store().row_root(inner_write_row) != nullptr);
}

void test_savepoint_update_rollback() {
  MVCCEngine engine;
  Transaction transaction = engine.begin();
  const std::uint64_t row = engine.insert(transaction, {"old"});

  engine.savepoint(transaction, "update-sp");
  const WriteResult updated =
      engine.update(transaction, row, {"new"}, true);
  MVCC_CHECK(updated.status == WriteStatus::Ok);
  MVCC_CHECK(row_has_value(engine.scan(transaction), row, "new"));

  engine.rollback_to_savepoint(transaction, "update-sp");
  MVCC_CHECK(row_has_value(engine.scan(transaction), row, "old"));

  engine.commit(transaction);
  MVCC_CHECK(row_has_value(engine.scan(engine.snapshot()), row, "old"));

  TupleVersionPtr root = engine.tuple_store().row_root(row);
  MVCC_CHECK(root != nullptr);
  if (root) {
    MVCC_CHECK(has_hint(root->header.hints, TupleHint::XmaxRolledBack));
  }
  MVCC_CHECK_EQ(engine.tuple_store().chain_version_ids(row).size(),
                std::size_t{2});
}

void test_update_chain_hot_and_snapshots() {
  MVCCEngine engine;

  Transaction first = engine.begin();
  MVCC_CHECK_EQ(first.xid(), FirstNormalXid);
  const std::uint64_t row = engine.insert(first, {"v0"});
  engine.commit(first);

  const Snapshot snapshot_v0 = engine.snapshot();
  MVCC_CHECK_EQ(snapshot_v0.xmax, std::uint32_t{4});

  Transaction second = engine.begin();
  MVCC_CHECK_EQ(second.xid(), std::uint32_t{4});
  const WriteResult hot_update =
      engine.update(second, row, {"v1-hot"}, true);
  MVCC_CHECK(hot_update.status == WriteStatus::Ok);
  engine.commit(second);

  const Snapshot snapshot_v1 = engine.snapshot();
  MVCC_CHECK_EQ(snapshot_v1.xmax, std::uint32_t{5});

  Transaction third = engine.begin();
  MVCC_CHECK_EQ(third.xid(), std::uint32_t{5});
  const WriteResult cold_update =
      engine.update(third, row, {"v2-cold"}, false);
  MVCC_CHECK(cold_update.status == WriteStatus::Ok);
  engine.commit(third);

  const Snapshot snapshot_v2 = engine.snapshot();
  MVCC_CHECK_EQ(snapshot_v2.xmax, std::uint32_t{6});

  MVCC_CHECK(row_has_value(engine.scan(snapshot_v0), row, "v0"));
  MVCC_CHECK(row_has_value(engine.scan(snapshot_v1), row, "v1-hot"));
  MVCC_CHECK(row_has_value(engine.scan(snapshot_v2), row, "v2-cold"));
  MVCC_CHECK(row_has_value(engine.scan(engine.snapshot()), row, "v2-cold"));

  TupleVersionPtr root = engine.tuple_store().row_root(row);
  MVCC_CHECK(root != nullptr);
  if (root != nullptr) {
    MVCC_CHECK(has_hint(root->header.hints, TupleHint::HotUpdated));
    TupleVersionPtr hot_successor = root->next.lock();
    MVCC_CHECK(hot_successor != nullptr);
    if (hot_successor) {
      MVCC_CHECK(has_hint(hot_successor->header.hints,
                          TupleHint::HotOnly));
      MVCC_CHECK(root->hot_link);
    }
  }

  const Snapshot current = engine.snapshot();
  VisibilityContext context;
  context.snapshot = &current;
  context.resolver = &engine;
  const ChainLookup lookup =
      find_visible_version(engine.tuple_store(), root->version_id, context);
  MVCC_CHECK(lookup.version != nullptr);
  if (lookup.version) {
    MVCC_CHECK(lookup.version->values.size() == 1);
    MVCC_CHECK(lookup.version->values.front() == "v2-cold");
  }
  MVCC_CHECK_EQ(lookup.trace.visited_version_ids.size(), std::size_t{3});
  MVCC_CHECK_EQ(lookup.trace.hot_link_source_ids.size(), std::size_t{1});
  MVCC_CHECK(!lookup.trace.cycle_detected);
  MVCC_CHECK(!lookup.trace.broken_link);
}

void test_vacuum_watermark_freezes_and_preserves_snapshot() {
  MVCCEngine engine;

  Transaction first = engine.begin();
  const std::uint64_t row = engine.insert(first, {"v0"});
  engine.commit(first);

  SnapshotLease old_snapshot = engine.acquire_snapshot();
  MVCC_CHECK_EQ(old_snapshot.snapshot().xmin, std::uint32_t{4});

  Transaction second = engine.begin();
  MVCC_CHECK(engine.update(second, row, {"v1"}, true).status ==
             WriteStatus::Ok);
  engine.commit(second);

  Transaction third = engine.begin();
  MVCC_CHECK(engine.update(third, row, {"v2"}, false).status ==
             WriteStatus::Ok);
  engine.commit(third);

  const VacuumStats first_vacuum = engine.vacuum();
  MVCC_CHECK_EQ(first_vacuum.removed_versions, std::uint64_t{1});
  MVCC_CHECK_EQ(first_vacuum.frozen_xmin, std::uint64_t{1});
  MVCC_CHECK_EQ(first_vacuum.watermark, std::uint32_t{4});
  MVCC_CHECK_EQ(first_vacuum.new_relfrozenxid, FrozenXid + 2U);

  MVCC_CHECK(row_has_value(engine.scan(old_snapshot.snapshot()), row, "v0"));
  MVCC_CHECK(row_has_value(engine.scan(engine.snapshot()), row, "v2"));

  const std::vector<std::uint64_t> chain =
      engine.tuple_store().chain_version_ids(row);
  MVCC_CHECK_EQ(chain.size(), std::size_t{2});
  TupleVersionPtr root = engine.tuple_store().row_root(row);
  MVCC_CHECK(root != nullptr);
  if (root) {
    MVCC_CHECK_EQ(root->header.xmin, FrozenXid);
    MVCC_CHECK(has_hint(root->header.hints, TupleHint::Frozen));
    TupleVersionPtr repaired_successor = root->next.lock();
    MVCC_CHECK(repaired_successor != nullptr);
    MVCC_CHECK_EQ(root->next_version_id, chain.back());
  }

  old_snapshot.release();
  const VacuumStats second_vacuum = engine.vacuum();
  MVCC_CHECK_EQ(second_vacuum.removed_versions, std::uint64_t{1});
  MVCC_CHECK_EQ(second_vacuum.frozen_xmin, std::uint64_t{1});
  MVCC_CHECK_EQ(second_vacuum.new_relfrozenxid, std::uint32_t{6});

  MVCC_CHECK(row_has_value(engine.scan(engine.snapshot()), row, "v2"));
  const std::vector<std::uint64_t> final_chain =
      engine.tuple_store().chain_version_ids(row);
  MVCC_CHECK_EQ(final_chain.size(), std::size_t{1});
  TupleVersionPtr final_root = engine.tuple_store().row_root(row);
  MVCC_CHECK(final_root != nullptr);
  if (final_root) {
    MVCC_CHECK_EQ(final_root->header.xmin, FrozenXid);
  }
}

void test_wrap_boundary_through_engine_and_freeze() {
  EngineConfig config;
  config.initial_next_xid = MaxXid;
  config.initial_relfrozenxid = MaxXid - std::uint32_t{10};
  MVCCEngine engine(config);

  Transaction before_wrap = engine.begin();
  MVCC_CHECK_EQ(before_wrap.xid(), MaxXid);
  const std::uint64_t old_row =
      engine.insert(before_wrap, {"across-2^32-1-to-3"});
  engine.commit(before_wrap);

  const Snapshot boundary_snapshot = engine.snapshot();
  MVCC_CHECK_EQ(boundary_snapshot.xmax, FirstNormalXid);
  MVCC_CHECK(row_has_value(engine.scan(boundary_snapshot), old_row,
                          "across-2^32-1-to-3"));

  Transaction after_wrap = engine.begin();
  MVCC_CHECK_EQ(after_wrap.xid(), FirstNormalXid);
  const std::uint64_t new_row =
      engine.insert(after_wrap, {"after-wrap"});
  engine.commit(after_wrap);

  const Snapshot after_wrap_snapshot = engine.snapshot();
  MVCC_CHECK_EQ(after_wrap_snapshot.xmax, std::uint32_t{4});
  MVCC_CHECK_EQ(engine.scan(boundary_snapshot).size(), std::size_t{1});

  const std::vector<Row> after_rows = engine.scan(after_wrap_snapshot);
  MVCC_CHECK_EQ(after_rows.size(), std::size_t{2});
  MVCC_CHECK(row_has_value(after_rows, old_row,
                          "across-2^32-1-to-3"));
  MVCC_CHECK(row_has_value(after_rows, new_row, "after-wrap"));

  const VacuumStats stats = engine.vacuum();
  MVCC_CHECK_EQ(stats.frozen_xmin, std::uint64_t{2});
  MVCC_CHECK_EQ(engine.xid_allocator().relfrozen_xid(),
                std::uint32_t{4});

  const std::vector<Row> current_rows = engine.scan(engine.snapshot());
  MVCC_CHECK_EQ(current_rows.size(), std::size_t{2});
  MVCC_CHECK(row_has_value(current_rows, old_row,
                           "across-2^32-1-to-3"));
  MVCC_CHECK(row_has_value(current_rows, new_row, "after-wrap"));
}

void test_wrap_guard_blocks_begin_then_vacuum_recovers() {
  const Xid critical_candidate =
      FirstNormalXid + kXidRedLineAge;
  EngineConfig config;
  config.initial_next_xid = critical_candidate;
  config.initial_relfrozenxid = FirstNormalXid;
  MVCCEngine engine(config);

  MVCC_CHECK_THROWS_AS(engine.begin(), XidWrapError);

  const VacuumStats stats = engine.vacuum();
  MVCC_CHECK(stats.wrap_redline_reached);
  MVCC_CHECK_EQ(stats.watermark, critical_candidate);
  MVCC_CHECK_EQ(stats.new_relfrozenxid, critical_candidate);

  Transaction recovered = engine.begin();
  MVCC_CHECK_EQ(recovered.xid(), critical_candidate);
  engine.rollback(recovered);
}

void test_chain_pointer_safety() {
  TupleStore store;
  TupleHeader first_header;
  first_header.xmin = 11;
  first_header.cid = 0;
  TupleVersionPtr first =
      store.create_version(/*row_id=*/1, first_header, {"a"});
  TupleHeader second_header = first_header;
  second_header.xmin = 12;
  TupleVersionPtr second =
      store.create_version(/*row_id=*/1, second_header, {"b"});

  first->next_version_id = second->version_id;
  first->next = second;
  second->next_version_id = first->version_id;
  second->next = first;

  const ChainTrace cycle_trace =
      trace_update_chain(store, first->version_id);
  MVCC_CHECK(cycle_trace.cycle_detected);
  MVCC_CHECK_EQ(cycle_trace.visited_version_ids.size(), std::size_t{2});

  TupleStore broken_store;
  TupleVersionPtr broken =
      broken_store.create_version(/*row_id=*/2, TupleHeader{}, {"c"});
  broken->next_version_id = 9999;
  const ChainTrace broken_trace =
      trace_update_chain(broken_store, broken->version_id);
  MVCC_CHECK(broken_trace.broken_link);
}

void test_concurrent_snapshot_readers() {
  MVCCEngine engine;

  Transaction t0 = engine.begin();
  const std::uint64_t row = engine.insert(t0, {"s0"});
  engine.commit(t0);
  const Snapshot s0 = engine.snapshot();

  Transaction t1 = engine.begin();
  MVCC_CHECK(engine.update(t1, row, {"s1"}, true).status ==
             WriteStatus::Ok);
  engine.commit(t1);
  const Snapshot s1 = engine.snapshot();

  Transaction t2 = engine.begin();
  MVCC_CHECK(engine.update(t2, row, {"s2"}, false).status ==
             WriteStatus::Ok);
  engine.commit(t2);
  const Snapshot s2 = engine.snapshot();

  const std::vector<Snapshot> snapshots = {s0, s1, s2};
  const std::vector<std::string> expected = {"s0", "s1", "s2"};
  std::atomic<int> errors{0};

  constexpr int reader_threads = 8;
  constexpr int iterations = 250;
  auto worker = [&](int worker_id) {
    for (int iteration = 0; iteration < iterations; ++iteration) {
      const std::size_t snapshot_index =
          static_cast<std::size_t>((iteration + worker_id) % 3);
      const std::vector<Row> rows = engine.scan(snapshots[snapshot_index]);
      if (!row_has_value(rows, row, expected[snapshot_index])) {
        errors.fetch_add(1, std::memory_order_relaxed);
      }
    }
  };

  std::vector<std::thread> threads;
  threads.reserve(reader_threads);
  for (int worker_id = 0; worker_id < reader_threads; ++worker_id) {
    threads.emplace_back(worker, worker_id);
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  MVCC_CHECK_EQ(errors.load(std::memory_order_relaxed), 0);
}

void test_concurrent_writers_and_readers() {
  MVCCEngine engine;
  std::atomic<int> errors{0};
  constexpr int writer_count = 24;
  constexpr int reader_thread_count = 4;
  constexpr int reader_iterations = 100;

  std::thread writer([&]() {
    for (int index = 0; index < writer_count; ++index) {
      try {
        Transaction transaction = engine.begin();
        const std::uint64_t row_id =
            engine.insert(transaction, {"row-" + std::to_string(index)});
        if (row_id != static_cast<std::uint64_t>(index) + 1U) {
          errors.fetch_add(1, std::memory_order_relaxed);
        }
        engine.commit(transaction);
      } catch (const std::exception&) {
        errors.fetch_add(1, std::memory_order_relaxed);
      }
    }
  });

  std::vector<std::thread> readers;
  readers.reserve(reader_thread_count);
  for (int thread_index = 0; thread_index < reader_thread_count;
       ++thread_index) {
    readers.emplace_back([&]() {
      for (int iteration = 0; iteration < reader_iterations; ++iteration) {
        const Snapshot snapshot = engine.snapshot();
        const std::vector<Row> rows = engine.scan(snapshot);
        for (const Row& row : rows) {
          if (row.values.size() != 1 ||
              row.values.front().rfind("row-", 0) != 0) {
            errors.fetch_add(1, std::memory_order_relaxed);
            continue;
          }
          const std::string suffix = row.values.front().substr(4);
          std::uint64_t expected_index = 0;
          try {
            expected_index = std::stoull(suffix);
          } catch (const std::exception&) {
            errors.fetch_add(1, std::memory_order_relaxed);
            continue;
          }
          if (row.row_id != expected_index + 1U) {
            errors.fetch_add(1, std::memory_order_relaxed);
          }
        }
      }
    });
  }

  writer.join();
  for (std::thread& reader : readers) {
    reader.join();
  }

  const std::vector<Row> final_rows = engine.scan(engine.snapshot());
  MVCC_CHECK_EQ(final_rows.size(), std::size_t{writer_count});
  MVCC_CHECK_EQ(errors.load(std::memory_order_relaxed), 0);
}

}  // namespace

int main() {
  test_xid_core_and_wrap_boundary();
  test_pure_mvcc_rules();
  test_nested_savepoints();
  test_savepoint_update_rollback();
  test_update_chain_hot_and_snapshots();
  test_vacuum_watermark_freezes_and_preserves_snapshot();
  test_wrap_boundary_through_engine_and_freeze();
  test_wrap_guard_blocks_begin_then_vacuum_recovers();
  test_chain_pointer_safety();
  test_concurrent_snapshot_readers();
  test_concurrent_writers_and_readers();

  std::cout << "MVCC tests: " << g_checks << " checks, " << g_failures
            << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
