package percolator

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func pin(t *testing.T, store *Store, key Key, shard ShardID) {
	t.Helper()
	if err := store.PinKey(key, shard); err != nil {
		t.Fatalf("PinKey(%q, %q): %v", key, shard, err)
	}
}

func mustGet(t *testing.T, store *Store, key Key, ts uint64) (string, bool) {
	t.Helper()
	value, ok, err := store.Get(key, ts)
	if err != nil {
		t.Fatalf("Get(%q, %d): %v", key, ts, err)
	}
	return string(value), ok
}

func TestReadAdvancesMaxTSAndAsyncMinCommitPreservesConsistency(t *testing.T) {
	store := NewStore("region-0")

	first := store.Begin(1)
	prewrite, err := first.Prewrite(
		[]WriteIntent{PutIntent("key", []byte("old"))},
		PrewriteOptions{OnePC: true, MaxCommitTS: 100},
	)
	if err != nil {
		t.Fatalf("initial 1PC prewrite: %v", err)
	}
	if !prewrite.Committed {
		t.Fatal("initial write did not take the 1PC path")
	}

	if got, ok := mustGet(t, store, "key", 50); !ok || got != "old" {
		t.Fatalf("read at 50 = (%q, %v), want (old, true)", got, ok)
	}
	if got, ok := store.MaxTS("region-0"); !ok || got != 50 {
		t.Fatalf("max_ts after read = %d, want 50", got)
	}

	second := store.Begin(10)
	async, err := second.Prewrite(
		[]WriteIntent{PutIntent("key", []byte("new"))},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 1000},
	)
	if err != nil {
		t.Fatalf("async prewrite: %v", err)
	}
	if !async.UseAsyncCommit {
		t.Fatalf("async prewrite unexpectedly fell back: %s", async.FallbackReason)
	}
	if async.MinCommitTS != 51 {
		t.Fatalf("min_commit_ts = %d, want 51 (max_ts + 1)", async.MinCommitTS)
	}

	commit, err := second.Commit()
	if err != nil {
		t.Fatalf("async commit: %v", err)
	}
	if commit.CommitTS != 51 {
		t.Fatalf("commit_ts = %d, want 51", commit.CommitTS)
	}

	if got, ok := mustGet(t, store, "key", 50); !ok || got != "old" {
		t.Fatalf("read at 50 after commit = (%q, %v), want old snapshot", got, ok)
	}
	if got, ok := mustGet(t, store, "key", 51); !ok || got != "new" {
		t.Fatalf("read at 51 = (%q, %v), want new value", got, ok)
	}

	// A regular read of even a missing key must still move max_ts. The explicit
	// min_commit_ts-constrained check is the exception.
	if _, ok, err := store.Get("absent", 100); err != nil || ok {
		t.Fatalf("read absent key: ok=%v err=%v", ok, err)
	}
	if maxTS, _ := store.MaxTS("region-0"); maxTS != 100 {
		t.Fatalf("max_ts after absent read = %d, want 100", maxTS)
	}
	if _, ok, err := store.GetForCommitCheck("absent", 200, 201); err != nil || ok {
		t.Fatalf("constrained check: ok=%v err=%v", ok, err)
	}
	if maxTS, _ := store.MaxTS("region-0"); maxTS != 100 {
		t.Fatalf("constrained check advanced max_ts to %d, want 100", maxTS)
	}
}

func TestAsyncCommitFallsBackWhenMinCommitExceedsLimit(t *testing.T) {
	store := NewStore("region-0")
	shard := store.ShardForKey("key")
	shard.AdvanceMaxTS(100)

	txn := store.Begin(5)
	result, err := txn.Prewrite(
		[]WriteIntent{PutIntent("key", []byte("value"))},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 50},
	)
	if err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	if !result.Fallback {
		t.Fatal("prewrite did not report fallback")
	}
	if result.UseAsyncCommit || txn.UseAsyncCommit() {
		t.Fatal("async commit marker was not cleared")
	}
	if result.MinCommitTSByShard["region-0"] != 101 {
		t.Fatalf("shard min_commit_ts = %d, want 101", result.MinCommitTSByShard["region-0"])
	}

	lock, ok := shard.GetLock("key")
	if !ok {
		t.Fatal("ordinary 2PC fallback did not write a lock")
	}
	if lock.UseAsyncCommit {
		t.Fatal("fallback lock still carries use_async_commit")
	}
	if len(lock.Secondaries) != 0 {
		t.Fatalf("fallback lock has secondaries: %v", lock.Secondaries)
	}

	commit, err := txn.Commit()
	if err != nil {
		t.Fatalf("commit fallback transaction: %v", err)
	}
	if commit.CommitTS != 101 {
		t.Fatalf("commit_ts = %d, want 101", commit.CommitTS)
	}
	if got, ok := mustGet(t, store, "key", 101); !ok || got != "value" {
		t.Fatalf("read committed value = (%q, %v)", got, ok)
	}
}

func TestOnePCIsLockFreeAndAtomic(t *testing.T) {
	store := NewStore("region-0")
	store.ShardForKey("a").AdvanceMaxTS(10)

	txn := store.Begin(5)
	result, err := txn.Prewrite(
		[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
		PrewriteOptions{OnePC: true, MaxCommitTS: 100},
	)
	if err != nil {
		t.Fatalf("1PC prewrite: %v", err)
	}
	if !result.Committed || !result.OnePC {
		t.Fatalf("unexpected 1PC result: %+v", result)
	}
	if result.CommitTS != 11 {
		t.Fatalf("1PC commit_ts = %d, want 11", result.CommitTS)
	}
	shard, _ := store.Shard("region-0")
	if locks := shard.Locks(); len(locks) != 0 {
		t.Fatalf("1PC left %d locks", len(locks))
	}

	if got, ok := mustGet(t, store, "a", 10); ok {
		t.Fatalf("1PC became visible at 10: %q", got)
	}
	for _, key := range []Key{"a", "b"} {
		value, ok, err := store.Get(key, 11)
		if err != nil || !ok {
			t.Fatalf("Get(%q, 11): ok=%v err=%v", key, ok, err)
		}
		want := map[Key]string{"a": "A", "b": "B"}[key]
		if string(value) != want {
			t.Fatalf("Get(%q, 11) = %q", key, value)
		}
		for _, record := range shard.GetWrites(key) {
			if record.Kind != WriteKindRollback && record.CommitTS != 11 {
				t.Fatalf("1PC write on %q has commit_ts %d", key, record.CommitTS)
			}
		}
	}
}

func TestOnePCFallsBackForMultiShardAndTooHighTimestamp(t *testing.T) {
	t.Run("multi-shard", func(t *testing.T) {
		store := NewStore("region-0", "region-1")
		pin(t, store, "a", "region-0")
		pin(t, store, "b", "region-1")

		txn := store.Begin(5)
		result, err := txn.Prewrite(
			[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
			PrewriteOptions{OnePC: true, MaxCommitTS: 100},
		)
		if err != nil {
			t.Fatalf("prewrite: %v", err)
		}
		if result.OnePC || result.Committed {
			t.Fatal("multi-shard 1PC unexpectedly committed")
		}
		if !result.Fallback {
			t.Fatal("multi-shard 1PC did not report fallback")
		}
		if _, ok := store.ShardForKey("a").GetLock("a"); !ok {
			t.Fatal("fallback did not write a lock")
		}
		if _, err := txn.Commit(); err != nil {
			t.Fatalf("fallback commit: %v", err)
		}
	})

	t.Run("too-high-timestamp", func(t *testing.T) {
		store := NewStore("region-0")
		store.ShardForKey("a").AdvanceMaxTS(10)
		txn := store.Begin(5)
		result, err := txn.Prewrite(
			[]WriteIntent{PutIntent("a", []byte("A"))},
			PrewriteOptions{OnePC: true, MaxCommitTS: 10},
		)
		if err != nil {
			t.Fatalf("prewrite: %v", err)
		}
		if result.OnePC || result.Committed || !result.Fallback {
			t.Fatalf("unexpected 1PC fallback result: %+v", result)
		}
		if _, ok := store.ShardForKey("a").GetLock("a"); !ok {
			t.Fatal("fallback did not write an ordinary lock")
		}
	})
}

func TestResolveAsyncCommitUnderConcurrentReaders(t *testing.T) {
	store := NewStore("region-0", "region-1")
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-1")
	pin(t, store, "c", "region-0")
	store.ShardForKey("a").AdvanceMaxTS(20)
	store.ShardForKey("b").AdvanceMaxTS(30)

	txn := store.Begin(10)
	prewrite, err := txn.Prewrite(
		[]WriteIntent{
			PutIntent("a", []byte("A")),
			PutIntent("b", []byte("B")),
			PutIntent("c", []byte("C")),
		},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 1000},
	)
	if err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	if prewrite.MinCommitTS != 31 {
		t.Fatalf("min_commit_ts = %d, want 31", prewrite.MinCommitTS)
	}
	if got := prewrite.MinCommitTSByShard["region-0"]; got != 21 {
		t.Fatalf("region-0 min_commit_ts = %d, want 21", got)
	}
	if got := prewrite.MinCommitTSByShard["region-1"]; got != 31 {
		t.Fatalf("region-1 min_commit_ts = %d, want 31", got)
	}

	primaryLock, ok := store.ShardForKey("a").GetLock("a")
	if !ok || !primaryLock.UseAsyncCommit {
		t.Fatal("primary async lock is missing")
	}
	if len(primaryLock.Secondaries) != 2 {
		t.Fatalf("primary secondaries = %v, want two keys", primaryLock.Secondaries)
	}

	commit, err := txn.CommitWithOptions(CommitOptions{LeaveLocks: true})
	if err != nil {
		t.Fatalf("leave async locks: %v", err)
	}
	if !commit.LocksRemain || commit.CommitTS != 31 {
		t.Fatalf("unexpected async ack result: %+v", commit)
	}

	const readers = 48
	start := make(chan struct{})
	var wg sync.WaitGroup
	errs := make(chan error, readers)
	var committedResolvers atomic.Int32
	for i := 0; i < readers; i++ {
		key := []Key{"a", "b", "c"}[i%3]
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			result, err := store.ResolveLock(10)
			if err != nil {
				errs <- err
				return
			}
			if result.Outcome == ResolveCommitted {
				if result.CommitTS != 31 || result.Reason != ResolveReasonAsyncAllPresent {
					errs <- errors.New("resolver chose the wrong async outcome")
					return
				}
				committedResolvers.Add(1)
			}
			value, ok, err := store.Get(key, 31)
			if err != nil {
				errs <- err
				return
			}
			want := map[Key]string{"a": "A", "b": "B", "c": "C"}[key]
			if !ok || string(value) != want {
				errs <- errors.New("reader observed a non-committed async value")
			}
		}()
	}
	close(start)
	wg.Wait()
	close(errs)
	for err := range errs {
		t.Error(err)
	}
	if committedResolvers.Load() != 1 {
		t.Fatalf("committed resolver count = %d, want 1", committedResolvers.Load())
	}

	for _, shard := range store.Shards() {
		if locks := shard.Locks(); len(locks) != 0 {
			t.Fatalf("shard %s still has %d locks", shard.ID(), len(locks))
		}
	}
	for _, key := range []Key{"a", "b", "c"} {
		records := store.ShardForKey(key).GetWrites(key)
		found := false
		for _, record := range records {
			if record.StartTS == 10 && record.Kind != WriteKindRollback {
				found = true
				if record.CommitTS != 31 {
					t.Fatalf("key %q commit_ts = %d, want 31", key, record.CommitTS)
				}
			}
		}
		if !found {
			t.Fatalf("key %q has no commit record", key)
		}
	}
}

func TestResolveAsyncCommitRollsBackMissingSecondaryAndProtectsRollback(t *testing.T) {
	store := NewStore("region-0", "region-1")
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-1")
	pin(t, store, "c", "region-0")

	txn := store.Begin(10)
	if _, err := txn.Prewrite(
		[]WriteIntent{
			PutIntent("a", []byte("A")),
			PutIntent("b", []byte("B")),
			PutIntent("c", []byte("C")),
		},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 100},
	); err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	// The coordinator died while one secondary prewrite never became durable.
	store.ShardForKey("b").DeleteLock("b")

	const resolvers = 12
	start := make(chan struct{})
	var wg sync.WaitGroup
	results := make(chan ResolveResult, resolvers)
	errs := make(chan error, resolvers)
	for i := 0; i < resolvers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			result, err := store.ResolveLock(10)
			if err != nil {
				errs <- err
				return
			}
			results <- result
		}()
	}
	close(start)
	wg.Wait()
	close(results)
	close(errs)
	for err := range errs {
		t.Error(err)
	}

	rolledBack := 0
	for result := range results {
		if result.Outcome == ResolveRolledBack {
			rolledBack++
			if result.Reason != ResolveReasonSecondaryMissing {
				t.Fatalf("rollback reason = %q, want %q", result.Reason, ResolveReasonSecondaryMissing)
			}
		}
	}
	if rolledBack != 1 {
		t.Fatalf("rollback resolver count = %d, want 1", rolledBack)
	}
	for _, key := range []Key{"a", "b", "c"} {
		shard := store.ShardForKey(key)
		if _, ok := shard.GetLock(key); ok {
			t.Fatalf("key %q still locked after rollback", key)
		}
		if !shard.hasRollbackLocked(key, 10) {
			t.Fatalf("key %q has no rollback protection record", key)
		}
	}

	delayed := store.Begin(10)
	_, err := delayed.Prewrite(
		[]WriteIntent{PutIntent("b", []byte("resurrected"))},
		PrewriteOptions{},
	)
	if !errors.Is(err, ErrProtectedRollback) {
		t.Fatalf("delayed prewrite error = %v, want ErrProtectedRollback", err)
	}
	if _, ok := store.ShardForKey("b").GetLock("b"); ok {
		t.Fatal("delayed prewrite recreated a lock after rollback")
	}
	if value, ok := mustGet(t, store, "b", 20); ok {
		t.Fatalf("rolled-back transaction became visible: %q", value)
	}
}

func TestResolveRollbackRecordWins(t *testing.T) {
	store := NewStore("region-0")
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-0")
	shard, _ := store.Shard("region-0")
	if err := shard.PutLock(Lock{
		Key:            "a",
		Primary:        "a",
		StartTS:        10,
		MinCommitTS:    11,
		Op:             OpPut,
		Value:          []byte("A"),
		UseAsyncCommit: true,
		Secondaries:    []Key{"b"},
	}); err != nil {
		t.Fatal(err)
	}
	if err := shard.PutLock(Lock{
		Key:            "b",
		Primary:        "a",
		StartTS:        10,
		MinCommitTS:    11,
		Op:             OpPut,
		Value:          []byte("B"),
		UseAsyncCommit: true,
	}); err != nil {
		t.Fatal(err)
	}
	shard.AddWrite("b", WriteRecord{Kind: WriteKindRollback, StartTS: 10, CommitTS: 10})

	result, err := store.ResolveLock(10)
	if err != nil {
		t.Fatalf("resolve: %v", err)
	}
	if result.Outcome != ResolveRolledBack || result.Reason != ResolveReasonRollbackRecord {
		t.Fatalf("result = %+v, want rollback record outcome", result)
	}
	if _, ok := shard.GetLock("a"); ok {
		t.Fatal("primary lock survived rollback")
	}
}

func TestNonAsyncExpiredLockIsNotTreatedAsAsyncCommit(t *testing.T) {
	now := time.Unix(1000, 0)
	store := NewStore("region-0")
	store.SetClock(func() time.Time { return now })
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-0")

	txn := store.Begin(10)
	if _, err := txn.Prewrite(
		[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
		PrewriteOptions{TTL: time.Second},
	); err != nil {
		t.Fatalf("prewrite: %v", err)
	}

	result, err := store.ResolveLock(10)
	if !errors.Is(err, ErrLockPending) {
		t.Fatalf("resolve before expiry error = %v, want ErrLockPending", err)
	}
	if result.Outcome != ResolvePending || result.Async {
		t.Fatalf("unexpected pending result: %+v", result)
	}
	if _, ok := store.ShardForKey("a").GetLock("a"); !ok {
		t.Fatal("non-async lock was removed before expiry")
	}

	now = now.Add(2 * time.Second)
	result, err = store.ResolveLock(10)
	if err != nil {
		t.Fatalf("resolve expired non-async lock: %v", err)
	}
	if result.Outcome != ResolveRolledBack || !result.Expired || result.Async {
		t.Fatalf("unexpected expired result: %+v", result)
	}
	if result.Reason != ResolveReasonNonAsyncExpired {
		t.Fatalf("reason = %q, want %q", result.Reason, ResolveReasonNonAsyncExpired)
	}
}

func TestExpiredAsyncLockStillUsesSecondaryDetermination(t *testing.T) {
	now := time.Unix(1000, 0)
	store := NewStore("region-0")
	store.SetClock(func() time.Time { return now })
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-0")

	txn := store.Begin(10)
	if _, err := txn.Prewrite(
		[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 100, TTL: time.Second},
	); err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	now = now.Add(2 * time.Second)

	result, err := store.ResolveLock(10)
	if err != nil {
		t.Fatalf("resolve: %v", err)
	}
	if result.Outcome != ResolveCommitted || !result.Async || !result.Expired {
		t.Fatalf("unexpected async expiry result: %+v", result)
	}
	if result.CommitTS != 11 {
		t.Fatalf("commit_ts = %d, want 11", result.CommitTS)
	}
}

func TestDeleteCommitAndRollbackProtection(t *testing.T) {
	store := NewStore("region-0")
	pin(t, store, "k", "region-0")

	put := store.Begin(1)
	result, err := put.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("value"))},
		PrewriteOptions{OnePC: true, MaxCommitTS: 100},
	)
	if err != nil || !result.Committed {
		t.Fatalf("put: result=%+v err=%v", result, err)
	}

	del := store.Begin(3)
	delResult, err := del.Prewrite(
		[]WriteIntent{DeleteIntent("k")},
		PrewriteOptions{OnePC: true, MaxCommitTS: 100},
	)
	if err != nil || !delResult.Committed {
		t.Fatalf("delete: result=%+v err=%v", delResult, err)
	}
	if got, ok := mustGet(t, store, "k", delResult.CommitTS); ok {
		t.Fatalf("deleted key visible as %q", got)
	}

	aborted := store.Begin(20)
	if _, err := aborted.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("aborted"))},
		PrewriteOptions{},
	); err != nil {
		t.Fatalf("aborted prewrite: %v", err)
	}
	if err := aborted.Rollback(); err != nil {
		t.Fatalf("rollback: %v", err)
	}
	late := store.Begin(20)
	_, err = late.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("late"))},
		PrewriteOptions{},
	)
	if !errors.Is(err, ErrProtectedRollback) {
		t.Fatalf("late prewrite error = %v, want ErrProtectedRollback", err)
	}
}

func TestPrewriteRejectsNewerWriteAndExistingLock(t *testing.T) {
	store := NewStore("region-0")

	first := store.Begin(1)
	result, err := first.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("v1"))},
		PrewriteOptions{OnePC: true, MaxCommitTS: 100},
	)
	if err != nil {
		t.Fatalf("first prewrite: %v", err)
	}

	older := store.Begin(result.CommitTS)
	if _, err := older.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("older"))},
		PrewriteOptions{},
	); !errors.Is(err, ErrWriteConflict) {
		t.Fatalf("newer-write conflict error = %v, want ErrWriteConflict", err)
	}

	locker := store.Begin(result.CommitTS + 10)
	if _, err := locker.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("locked"))},
		PrewriteOptions{},
	); err != nil {
		t.Fatalf("locker prewrite: %v", err)
	}
	contender := store.Begin(result.CommitTS + 20)
	if _, err := contender.Prewrite(
		[]WriteIntent{PutIntent("k", []byte("contender"))},
		PrewriteOptions{},
	); !errors.Is(err, ErrLockExists) {
		t.Fatalf("existing-lock error = %v, want ErrLockExists", err)
	}
}

func TestResolveAfterPrimaryCommitClearsSecondaryLocks(t *testing.T) {
	store := NewStore("region-0", "region-1")
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-1")

	txn := store.Begin(10)
	if _, err := txn.Prewrite(
		[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 100},
	); err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	// Coordinator wrote the primary commit record, then crashed before applying
	// the secondary commit record and cleaning up the primary lock.
	store.ShardForKey("a").AddWrite("a", WriteRecord{
		Kind:     WriteKindPut,
		StartTS:  10,
		CommitTS: 11,
		Value:    []byte("A"),
	})
	store.ShardForKey("a").DeleteLock("a")

	result, err := store.ResolveLock(10)
	if err != nil {
		t.Fatalf("resolve: %v", err)
	}
	if result.Outcome != ResolveCommitted || result.CommitTS != 11 {
		t.Fatalf("unexpected recovery result: %+v", result)
	}
	if _, ok := store.ShardForKey("b").GetLock("b"); ok {
		t.Fatal("secondary lock survived primary-commit recovery")
	}
	if got, ok := mustGet(t, store, "b", 11); !ok || got != "B" {
		t.Fatalf("secondary read = (%q, %v), want (B, true)", got, ok)
	}
}

func TestStaleRollbackCannotHideResolvedCommit(t *testing.T) {
	store := NewStore("region-0")
	pin(t, store, "a", "region-0")
	pin(t, store, "b", "region-0")

	txn := store.Begin(10)
	if _, err := txn.Prewrite(
		[]WriteIntent{PutIntent("a", []byte("A")), PutIntent("b", []byte("B"))},
		PrewriteOptions{UseAsyncCommit: true, MaxCommitTS: 100},
	); err != nil {
		t.Fatalf("prewrite: %v", err)
	}
	result, err := store.ResolveLock(10)
	if err != nil || result.Outcome != ResolveCommitted {
		t.Fatalf("resolve: result=%+v err=%v", result, err)
	}

	if err := txn.Rollback(); !errors.Is(err, ErrAlreadyFinalized) {
		t.Fatalf("stale rollback error = %v, want ErrAlreadyFinalized", err)
	}
	shard, _ := store.Shard("region-0")
	for _, key := range []Key{"a", "b"} {
		if shard.hasRollbackLocked(key, 10) {
			t.Fatalf("stale rollback added protection on %q", key)
		}
	}
	if got, ok := mustGet(t, store, "a", 11); !ok || got != "A" {
		t.Fatalf("committed value was hidden: (%q, %v)", got, ok)
	}
}
