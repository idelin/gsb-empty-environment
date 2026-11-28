#include "mvcc/mvcc.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Fail(const char* expression, const char* file, int line)
{
    ++failures;
    std::cerr << file << ':' << line << ": CHECK failed: " << expression << '\n';
}

#define CHECK(expression) \
    do { \
        if (!(expression)) { \
            Fail(#expression, __FILE__, __LINE__); \
        } \
    } while (false)

void TestXidWrapComparison()
{
    using namespace mvcc;

    CHECK(NextNormalXid(0xFFFFFFFEU) == 0xFFFFFFFFU);
    CHECK(NextNormalXid(0xFFFFFFFFU) == kFirstNormalXid);
    CHECK(NextNormalXid(kFrozenXid) == kFirstNormalXid);
    CHECK(PreviousNormalXid(kFirstNormalXid) == kMaxXid);

    CHECK(XidPrecedes(0xFFFFFFFEU, kFirstNormalXid));
    CHECK(XidFollows(kFirstNormalXid, 0xFFFFFFFEU));
    CHECK(XidPrecedes(100U, 200U));
    CHECK(XidFollows(200U, 100U));
    CHECK(XidAge(0xFFFFFFFEU, kFirstNormalXid) == 5U);
    CHECK(XidPrecedes(kFrozenXid, 0xFFFFFFFEU));
    CHECK(XidFollows(0xFFFFFFFEU, kFrozenXid));
    CHECK(XidPrecedes(kInvalidXid, kBootstrapXid));

    CHECK(XidInHalfOpenRange(0xFFFFFFFFU, 0xFFFFFFFEU, kFirstNormalXid));
    CHECK(!XidInHalfOpenRange(kFirstNormalXid, 0xFFFFFFFEU, kFirstNormalXid));
    CHECK(IsReservedXid(kInvalidXid));
    CHECK(IsReservedXid(kBootstrapXid));
    CHECK(IsReservedXid(kFrozenXid));
    CHECK(!IsReservedXid(kFirstNormalXid));
}

void TestClogAndSnapshot()
{
    using namespace mvcc;

    Clog clog;
    clog.SetStatus(3U, TransactionStatus::Committed);
    clog.SetStatus(4U, TransactionStatus::Aborted);
    clog.SetStatus(5U, TransactionStatus::InProgress);

    CHECK(clog.GetStatus(kInvalidXid) == TransactionStatus::Unknown);
    CHECK(clog.GetStatus(kBootstrapXid) == TransactionStatus::Committed);
    CHECK(clog.GetStatus(kFrozenXid) == TransactionStatus::Frozen);
    CHECK(clog.IsCommitted(3U));
    CHECK(clog.IsAborted(4U));
    CHECK(clog.IsInProgress(5U));
    CHECK(clog.GetStatus(99U) == TransactionStatus::Unknown);

    Snapshot snapshot;
    snapshot.xmin = 4U;
    snapshot.xmax = 7U;
    snapshot.in_progress = {5U, 6U};

    CHECK(snapshot.IsVisible(3U, clog));
    CHECK(!snapshot.IsVisible(4U, clog));
    CHECK(!snapshot.IsVisible(5U, clog));
    CHECK(!snapshot.IsVisible(6U, clog));
    CHECK(!snapshot.IsVisible(7U, clog));
    CHECK(snapshot.IsVisible(5U, clog, 5U));
    CHECK(snapshot.IsVisible(kFrozenXid, clog));
    CHECK(!snapshot.IsVisible(kInvalidXid, clog));
}

void TestTransactionManagerWrap()
{
    using namespace mvcc;

    TransactionManager txns(0xFFFFFFFEU);
    const Xid old = txns.Begin();
    CHECK(old == 0xFFFFFFFEU);
    txns.Commit(old);
    CHECK(txns.NextXid() == 0xFFFFFFFFU);

    const Snapshot before_wrap = txns.GetSnapshot();
    CHECK(before_wrap.IsVisible(old, txns.GetClog()));

    txns.AdvanceNextXid(1U);
    CHECK(txns.NextXid() == kFirstNormalXid);

    const Snapshot after_wrap = txns.GetSnapshot();
    CHECK(after_wrap.IsVisible(old, txns.GetClog()));

    TransactionManager cycle(kFirstNormalXid);
    constexpr std::uint64_t kNormalXidCount = 0x100000000ULL - 3ULL;
    cycle.AdvanceNextXid(kNormalXidCount);
    CHECK(cycle.NextXid() == kFirstNormalXid);

    TransactionManager at_max(kMaxXid);
    const Xid maximum = at_max.Begin();
    CHECK(maximum == kMaxXid);
    at_max.Commit(maximum);
    CHECK(at_max.NextXid() == kFirstNormalXid);
}

void TestVisibilityAcrossXidWrap()
{
    using namespace mvcc;

    EngineConfig config;
    config.first_next_xid = 0xFFFFFFFEU;
    config.relfrozenxid = 0xFFFFFFFEU;
    config.page_capacity = 8U;
    MvccEngine engine(config);

    const Xid old = engine.BeginWriteTransaction();
    CHECK(old == 0xFFFFFFFEU);
    const TupleId row = engine.Insert(old, "before-wrap");
    engine.Commit(old);

    engine.AdvanceNextXid(1U);
    CHECK(engine.NextXid() == kFirstNormalXid);

    const Xid reader = engine.BeginReadTransaction();
    CHECK(reader == kFirstNormalXid);
    const Snapshot snapshot = engine.GetSnapshot(reader);
    CHECK(engine.IsVisible(reader, row, snapshot));

    const TupleId fresh = engine.Insert(reader, "after-wrap");
    engine.Commit(reader);

    const Snapshot next_snapshot = engine.GetSnapshot();
    CHECK(engine.IsVisible(kInvalidXid, row, next_snapshot));
    CHECK(engine.IsVisible(kInvalidXid, fresh, next_snapshot));
}

void TestFreezeSurvivesThreeBillionTransactions()
{
    using namespace mvcc;

    EngineConfig config;
    config.page_capacity = 8U;
    config.freeze_min_age = 50'000'000U;
    MvccEngine engine(config);

    const Xid writer = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(writer, "ancient");
    engine.Commit(writer);

    const VacuumStats initial_freeze = engine.VacuumFreeze();
    CHECK(initial_freeze.tuples_frozen == 1U);
    CHECK(engine.Heap().GetHeader(row).xmin == kFrozenXid);

    engine.AdvanceNextXid(3'000'000'000ULL);
    CHECK(engine.FrozenAge() >= kMaxXidAge);
    CHECK(engine.IsWriteBlocked());

    const Xid before_rejection = engine.NextXid();
    bool blocked = false;
    try {
        (void)engine.BeginWriteTransaction();
    } catch (const AntiWraparoundError& error) {
        blocked = true;
        CHECK(error.Age() >= kMaxXidAge);
    }
    CHECK(blocked);
    CHECK(engine.NextXid() == before_rejection);

    const Snapshot frozen_snapshot = engine.GetSnapshot();
    CHECK(engine.IsVisible(kInvalidXid, row, frozen_snapshot));
    CHECK(engine.Heap().VM().IsAllVisible(0U));
    CHECK(engine.Heap().VM().IsAllFrozen(0U));

    const Xid far_reader = engine.BeginReadTransaction();
    CHECK(engine.IsVisible(far_reader, row));
    engine.Commit(far_reader);

    const HeapTupleHeader header = engine.Heap().GetHeader(row);
    CHECK(header.xmin == kFrozenXid);
    CHECK(header.HasFlag(HEAP_XMIN_FROZEN));
    CHECK(engine.IsVisible(kInvalidXid, row));

    const VacuumStats rescue = engine.VacuumFreeze();
    CHECK(rescue.pages_skipped_frozen == 1U);
    CHECK(!engine.IsWriteBlocked());
    CHECK(engine.RelFrozenXid() == engine.NextXid());

    const Xid post_rescue_writer = engine.BeginWriteTransaction();
    engine.Commit(post_rescue_writer);
    CHECK(engine.IsVisible(kInvalidXid, row));
}

void TestAntiWraparoundHardBlock()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid creator = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(creator, "safety-line");
    engine.Commit(creator);

    engine.AdvanceNextXid(static_cast<std::uint64_t>(kMaxXidAge) - 1U);
    CHECK(engine.FrozenAge() == kMaxXidAge);
    CHECK(engine.IsWriteBlocked());

    const Xid before_rejection = engine.NextXid();
    bool blocked = false;
    try {
        (void)engine.BeginWriteTransaction();
    } catch (const AntiWraparoundError&) {
        blocked = true;
    }
    CHECK(blocked);
    CHECK(engine.NextXid() == before_rejection);

    const Xid read_only = engine.BeginReadTransaction();
    CHECK(engine.IsActive(read_only));
    engine.Commit(read_only);

    const Xid before_vacuum = engine.NextXid();
    const VacuumStats stats = engine.VacuumFreeze();
    CHECK(stats.new_relfrozenxid == before_vacuum);
    CHECK(stats.tuples_frozen == 1U);
    CHECK(engine.Heap().GetHeader(row).xmin == kFrozenXid);
    CHECK(!engine.IsWriteBlocked());

    const Xid writer = engine.BeginWriteTransaction();
    engine.Commit(writer);
}

void TestFreezeDoesNotOvertakeActiveXmin()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid warmup = engine.BeginReadTransaction();
    engine.Commit(warmup);

    const Xid active = engine.BeginWriteTransaction();
    CHECK(active == 4U);
    const VacuumStats stats = engine.VacuumFreeze();
    CHECK(stats.new_relfrozenxid == active);
    CHECK(engine.RelFrozenXid() == active);

    const TupleId late_row = engine.Insert(active, "late");
    CHECK(engine.Heap().GetHeader(late_row).xmin == active);
    CHECK(engine.Heap().GetHeader(late_row).xmin != kFrozenXid);
    engine.Commit(active);

    const VacuumStats after_commit = engine.VacuumFreeze();
    CHECK(after_commit.tuples_frozen == 1U);
    CHECK(engine.Heap().GetHeader(late_row).xmin == kFrozenXid);
}

void TestMultiXactSharedLocksAndMixedDelete()
{
    using namespace mvcc;

    EngineConfig config;
    config.page_capacity = 8U;
    MvccEngine engine(config);

    const Xid owner = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(owner, "locked-row");
    engine.Commit(owner);

    const Xid first = engine.BeginWriteTransaction();
    const Xid second = engine.BeginWriteTransaction();

    const LockResult first_lock = engine.LockForShare(first, row);
    CHECK(first_lock.outcome == LockOutcome::Acquired);
    CHECK(!engine.Heap().GetHeader(row).HasFlag(HEAP_XMAX_IS_MULTI));

    const LockResult second_lock = engine.LockForShare(second, row);
    CHECK(second_lock.outcome == LockOutcome::Acquired);
    const HeapTupleHeader multi_header = engine.Heap().GetHeader(row);
    CHECK(multi_header.HasFlag(HEAP_XMAX_IS_MULTI));
    CHECK(multi_header.HasFlag(HEAP_XMAX_LOCK_ONLY));

    const XmaxResolution locked = engine.ResolveXmax(row);
    CHECK(locked.is_multi);
    CHECK(locked.members.size() == 2U);
    CHECK(locked.lockers.size() == 2U);
    CHECK(!locked.deleter.has_value());

    const Xid updater = engine.BeginWriteTransaction();
    const LockResult exclusive = engine.LockForUpdate(updater, row);
    CHECK(exclusive.outcome == LockOutcome::Blocked);
    CHECK(exclusive.blocking_xids.size() == 2U);

    const WriteResult deletion = engine.Delete(updater, row);
    CHECK(deletion.applied);

    const XmaxResolution mixed = engine.ResolveXmax(row);
    CHECK(mixed.is_multi);
    CHECK(mixed.members.size() == 3U);
    CHECK(mixed.lockers.size() == 2U);
    CHECK(mixed.deleter.has_value());
    CHECK(*mixed.deleter == updater);
    CHECK(!engine.Heap().GetHeader(row).HasFlag(HEAP_XMAX_LOCK_ONLY));
    CHECK(!engine.IsVisible(updater, row));

    engine.Commit(updater);

    const Xid observer = engine.BeginReadTransaction();
    CHECK(!engine.IsVisible(observer, row));
    engine.Commit(observer);

    engine.Abort(second);
    engine.Commit(first);

    const VacuumStats stats = engine.Vacuum();
    CHECK(stats.multixact_members_removed >= 2U);
    CHECK(stats.tuples_removed == 1U);
    CHECK(engine.Heap().LiveTupleCount() == 0U);
    CHECK(engine.MultiXacts().Count() == 0U);
}

void TestMultiXactUpgradeAndAbortedMemberCleanup()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid owner = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(owner, "upgrade");
    engine.Commit(owner);

    const Xid first = engine.BeginWriteTransaction();
    const Xid second = engine.BeginWriteTransaction();
    CHECK(engine.LockForShare(first, row).Acquired());
    CHECK(engine.LockForShare(second, row).Acquired());
    CHECK(engine.Heap().GetHeader(row).HasFlag(HEAP_XMAX_IS_MULTI));

    engine.Abort(second);
    const LockResult upgraded = engine.LockForUpdate(first, row);
    CHECK(upgraded.outcome == LockOutcome::AlreadyHeld);

    const HeapTupleHeader header = engine.Heap().GetHeader(row);
    CHECK(!header.HasFlag(HEAP_XMAX_IS_MULTI));
    CHECK(header.xmax_action == XmaxAction::Lock);
    CHECK(header.xmax_lock_mode == LockMode::ForUpdate);

    engine.Commit(first);
    const VacuumStats stats = engine.Vacuum();
    CHECK(stats.multixact_members_removed >= 1U);
    CHECK(engine.MultiXacts().Count() == 0U);
}

void TestUpdateSnapshotVisibility()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid creator = engine.BeginWriteTransaction();
    const TupleId old_row = engine.Insert(creator, "old");
    engine.Commit(creator);

    const Xid updater = engine.BeginWriteTransaction();
    WriteResult update_result;
    const TupleId new_row = engine.Update(updater, old_row, "new", &update_result);
    CHECK(update_result.applied);
    CHECK(new_row != old_row);

    const Xid observer = engine.BeginReadTransaction();
    const Snapshot during_update = engine.GetSnapshot(observer);
    CHECK(engine.IsVisible(observer, old_row, during_update));
    CHECK(!engine.IsVisible(observer, new_row, during_update));

    engine.Commit(updater);
    const Snapshot after_update = engine.GetSnapshot(observer);
    CHECK(!engine.IsVisible(observer, old_row, after_update));
    CHECK(engine.IsVisible(observer, new_row, after_update));
    engine.Commit(observer);
}

void TestAbortedUpdateRestoresOldVersion()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid creator = engine.BeginWriteTransaction();
    const TupleId old_row = engine.Insert(creator, "stable");
    engine.Commit(creator);

    const Xid updater = engine.BeginWriteTransaction();
    WriteResult update_result;
    const TupleId aborted_row =
        engine.Update(updater, old_row, "rolled-back", &update_result);
    CHECK(update_result.applied);
    engine.Abort(updater);

    const Snapshot snapshot = engine.GetSnapshot();
    CHECK(engine.IsVisible(kInvalidXid, old_row, snapshot));
    CHECK(!engine.IsVisible(kInvalidXid, aborted_row, snapshot));

    const VacuumStats stats = engine.Vacuum();
    CHECK(stats.tuples_removed == 1U);
    CHECK(engine.Heap().LiveTupleCount() == 1U);
    CHECK(!engine.Heap().GetHeader(old_row).HasFlag(HEAP_XMAX_IS_MULTI));
    CHECK(engine.Heap().GetHeader(old_row).xmax == kInvalidXid);
}

void TestVisibilityMapLifecycle()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid first = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(first, "page-zero");
    engine.Commit(first);

    CHECK(!engine.Heap().VM().IsAllVisible(0U));
    const VacuumStats visible_stats = engine.Vacuum();
    CHECK(visible_stats.tuples_frozen == 0U);
    CHECK(engine.Heap().VM().IsAllVisible(0U));
    CHECK(!engine.Heap().VM().IsAllFrozen(0U));

    const VacuumStats skipped = engine.Vacuum();
    CHECK(skipped.pages_skipped_visible == 1U);

    const VacuumStats frozen_stats = engine.VacuumFreeze();
    CHECK(frozen_stats.tuples_frozen == 1U);
    CHECK(engine.Heap().VM().IsAllVisible(0U));
    CHECK(engine.Heap().VM().IsAllFrozen(0U));

    const VacuumStats frozen_skipped = engine.VacuumFreeze();
    CHECK(frozen_skipped.pages_skipped_frozen == 1U);

    const Xid deleter = engine.BeginWriteTransaction();
    const WriteResult deletion = engine.Delete(deleter, row);
    CHECK(deletion.applied);
    CHECK(!engine.Heap().VM().IsAllVisible(0U));
    CHECK(!engine.Heap().VM().IsAllFrozen(0U));
    engine.Commit(deleter);

    const VacuumStats removed = engine.VacuumFreeze();
    CHECK(removed.tuples_removed == 1U);
    CHECK(engine.Heap().LiveTupleCount() == 0U);
    CHECK(!engine.Heap().VM().IsAllVisible(0U));
    CHECK(!engine.Heap().VM().IsAllFrozen(0U));
}

void TestWriteClearsVisibilityMap()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid first = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(first, "a");
    engine.Commit(first);
    CHECK(engine.VacuumFreeze().tuples_frozen == 1U);
    CHECK(engine.Heap().VM().IsAllFrozen(0U));

    const Xid second = engine.BeginWriteTransaction();
    const TupleId appended = engine.Insert(second, "b");
    CHECK(!engine.Heap().VM().IsAllVisible(0U));
    CHECK(!engine.Heap().VM().IsAllFrozen(0U));
    engine.Commit(second);

    CHECK(engine.VacuumFreeze().tuples_frozen == 1U);
    CHECK(engine.Heap().VM().IsAllFrozen(0U));

    const Xid updater = engine.BeginWriteTransaction();
    WriteResult update_result;
    const TupleId replacement = engine.Update(updater, row, "aa", &update_result);
    CHECK(update_result.applied);
    CHECK(!engine.Heap().VM().IsAllVisible(0U));
    CHECK(!engine.Heap().VM().IsAllFrozen(0U));
    engine.Commit(updater);

    CHECK(engine.Heap().GetHeader(appended).xmin == kFrozenXid);
    const Snapshot snapshot = engine.GetSnapshot();
    CHECK(!engine.IsVisible(kInvalidXid, row, snapshot));
    CHECK(engine.IsVisible(kInvalidXid, replacement, snapshot));
    CHECK(engine.IsVisible(kInvalidXid, appended, snapshot));
}

void TestVacuumRespectsOldestXmin()
{
    using namespace mvcc;

    MvccEngine engine;
    const Xid creator = engine.BeginWriteTransaction();
    const TupleId row = engine.Insert(creator, "retain");
    engine.Commit(creator);

    const Xid old_snapshot_txn = engine.BeginReadTransaction();
    const Xid deleter = engine.BeginWriteTransaction();
    CHECK(engine.Delete(deleter, row).applied);
    engine.Commit(deleter);

    const VacuumStats retained = engine.Vacuum();
    CHECK(retained.tuples_removed == 0U);
    CHECK(engine.Heap().LiveTupleCount() == 1U);

    engine.Commit(old_snapshot_txn);
    const VacuumStats removed = engine.Vacuum();
    CHECK(removed.tuples_removed == 1U);
    CHECK(engine.Heap().LiveTupleCount() == 0U);
}

}  // namespace

int main()
{
    try {
        TestXidWrapComparison();
        TestClogAndSnapshot();
        TestTransactionManagerWrap();
        TestVisibilityAcrossXidWrap();
        TestFreezeSurvivesThreeBillionTransactions();
        TestAntiWraparoundHardBlock();
        TestFreezeDoesNotOvertakeActiveXmin();
        TestMultiXactSharedLocksAndMixedDelete();
        TestMultiXactUpgradeAndAbortedMemberCleanup();
        TestUpdateSnapshotVisibility();
        TestAbortedUpdateRestoresOldVersion();
        TestVisibilityMapLifecycle();
        TestWriteClearsVisibilityMap();
        TestVacuumRespectsOldestXmin();
    } catch (const std::exception& error) {
        std::cerr << "unexpected exception: " << error.what() << '\n';
        return 1;
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }

    std::cout << "all mvcc engine checks passed\n";
    return 0;
}
