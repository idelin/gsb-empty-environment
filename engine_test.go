package txengine

import (
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"
)

func TestBasicCommitSnapshotAndDelete(t *testing.T) {
	engine := NewMemoryEngine(7, WithTTL(time.Minute))

	old, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := old.Set("a", []byte("old")); err != nil {
		t.Fatal(err)
	}
	if err := old.Commit(); err != nil {
		t.Fatal(err)
	}
	if got := mustGet(t, engine, "a"); string(got) != "old" {
		t.Fatalf("a = %q, want old", got)
	}

	snapshot, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}

	txn, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("a", []byte("new")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("b", []byte("value")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Commit(); err != nil {
		t.Fatal(err)
	}

	value, ok, err := snapshot.Get("a")
	if err != nil {
		t.Fatal(err)
	}
	if !ok || string(value) != "old" {
		t.Fatalf("snapshot saw (%q, %v), want old", value, ok)
	}
	if got := mustGet(t, engine, "a"); string(got) != "new" {
		t.Fatalf("a = %q, want new", got)
	}

	del, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := del.Delete("a"); err != nil {
		t.Fatal(err)
	}
	if err := del.Commit(); err != nil {
		t.Fatal(err)
	}
	if _, ok, err := engine.Get("a"); err != nil || ok {
		t.Fatalf("deleted key: ok=%v err=%v", ok, err)
	}
}

func TestWriteWriteConflictAndUnexpiredLock(t *testing.T) {
	engine := NewMemoryEngine(3, WithTTL(time.Hour))

	first, _ := engine.Begin()
	if err := first.Set("a", []byte("1")); err != nil {
		t.Fatal(err)
	}
	if err := first.Prewrite("a"); err != nil {
		t.Fatal(err)
	}

	second, _ := engine.Begin()
	if err := second.Set("a", []byte("2")); err != nil {
		t.Fatal(err)
	}
	err := second.Prewrite()
	if !errors.Is(err, ErrLocked) {
		t.Fatalf("prewrite error = %v, want ErrLocked", err)
	}

	if err := first.Rollback(); err != nil {
		t.Fatal(err)
	}

	third, _ := engine.Begin()
	if err := third.Set("a", []byte("3")); err != nil {
		t.Fatal(err)
	}
	// Take the late snapshot before the third transaction commits, then let the
	// commit become visible while the late transaction is still open.
	late, _ := engine.Begin()
	if err := late.Set("a", []byte("late")); err != nil {
		t.Fatal(err)
	}
	if err := third.Commit(); err != nil {
		t.Fatal(err)
	}
	err = late.Prewrite()
	if !errors.Is(err, ErrWriteConflict) {
		t.Fatalf("prewrite error = %v, want ErrWriteConflict", err)
	}
}

func TestResolveAfterPrimaryCommitCrash(t *testing.T) {
	engine := NewMemoryEngine(5, WithTTL(time.Hour))
	injected := false
	engine.faultHook = func(point FaultPoint, key string) error {
		if point == FaultAfterPrimaryCommit && !injected {
			injected = true
			return errors.New("simulated coordinator crash")
		}
		return nil
	}

	txn, _ := engine.Begin()
	if err := txn.Set("a", []byte("A")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("b", []byte("B")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("c", []byte("C")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	if err := txn.Commit(); err == nil {
		t.Fatal("commit unexpectedly succeeded after injected crash")
	}

	// The primary commit record is durable, and the primary lock was not
	// removed.  Reading either a secondary or the primary itself must resolve
	// the transaction and expose every value.
	if got := mustGet(t, engine, "b"); string(got) != "B" {
		t.Fatalf("b = %q, want B", got)
	}
	for _, key := range []string{"a", "b", "c"} {
		value, ok, err := engine.Get(key)
		if err != nil || !ok {
			t.Fatalf("%s after resolution: ok=%v err=%v", key, ok, err)
		}
		if string(value) != map[string]string{"a": "A", "b": "B", "c": "C"}[key] {
			t.Fatalf("%s = %q", key, value)
		}
	}

	if _, err := engine.ResolveAllLocks(); err != nil {
		t.Fatal(err)
	}
	locks, err := engine.store.Scan(CFLock, nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(locks) != 0 {
		t.Fatalf("%d locks remain", len(locks))
	}
}

func TestPrimaryCommitWithLostSecondaryLock(t *testing.T) {
	engine := NewMemoryEngine(4, WithTTL(time.Hour))
	injected := false
	engine.faultHook = func(point FaultPoint, key string) error {
		if point == FaultBeforeSecondaryCommit && key == "b" && !injected {
			injected = true
			return errors.New("simulated secondary failure")
		}
		return nil
	}

	txn, _ := engine.Begin()
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	_ = txn.Set("c", []byte("C"))
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	if err := txn.Commit(); err == nil {
		t.Fatal("commit unexpectedly succeeded")
	}

	// Simulate a storage-level loss of the secondary lock.  The primary commit
	// record still proves the outcome, and resolving any surviving lock must
	// reconstruct the lost secondary's commit record from its prewritten data.
	if err := engine.store.Delete(CFLock, []byte("b")); err != nil {
		t.Fatal(err)
	}
	// The lost secondary has no lock to trigger normal resolution.  Its
	// prewritten Data version plus the primary's commit record are enough for a
	// reader to repair the missing Write record.
	if got := mustGet(t, engine, "b"); string(got) != "B" {
		t.Fatalf("b = %q, want B", got)
	}
	if _, _, err := engine.ResolveLock("c"); err != nil {
		t.Fatal(err)
	}
}

func TestTTLExpiryWinsAgainstDelayedCommit(t *testing.T) {
	clock := NewManualClock(time.Unix(100, 0))
	engine := NewMemoryEngine(3, WithTTL(time.Second), WithClock(clock))

	txn, _ := engine.Begin()
	if err := txn.Set("a", []byte("late")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("b", []byte("late")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}

	clock.Advance(2 * time.Second)

	// A reader resolves the expired lock and rolls the transaction back before
	// the delayed client gets to commit.
	if _, ok, err := engine.Get("a"); err != nil || ok {
		t.Fatalf("expired transaction visible: ok=%v err=%v", ok, err)
	}
	if err := txn.Commit(); !errors.Is(err, ErrTxnRolledBack) {
		t.Fatalf("late commit error = %v, want ErrTxnRolledBack", err)
	}
	if _, ok, err := engine.Get("b"); err != nil || ok {
		t.Fatalf("secondary survived rollback: ok=%v err=%v", ok, err)
	}
}

func TestAsyncCommitUsesMaximumMinCommitTS(t *testing.T) {
	clock := NewManualClock(time.Unix(200, 0))
	engine := NewMemoryEngine(6, WithTTL(time.Hour), WithClock(clock))

	txn, _ := engine.Begin()
	txn.SetAsyncCommit(true)
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	_ = txn.Set("c", []byte("C"))
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}

	var maxMin uint64
	for _, key := range []string{"a", "b", "c"} {
		lock, ok, err := engine.readLockLocked(key)
		if err != nil || !ok {
			t.Fatalf("lock %s: ok=%v err=%v", key, ok, err)
		}
		if lock.MinCommitTS == 0 || len(lock.Secondaries) != 2 || !lock.AsyncCommit {
			t.Fatalf("incomplete async lock: %+v", lock)
		}
		if lock.MinCommitTS > maxMin {
			maxMin = lock.MinCommitTS
		}
	}
	// Model a per-key min_commit_ts constraint that raises one secondary above
	// the transaction-wide prewrite bound.
	bLock, _, _ := engine.readLockLocked("b")
	bLock.MinCommitTS = maxMin + 100
	if err := engine.store.Put(CFLock, []byte("b"), EncodeLock(bLock)); err != nil {
		t.Fatal(err)
	}
	maxMin = bLock.MinCommitTS

	// Do not call Commit: an async transaction whose complete prewrite is
	// observable is recoverable by any reader.  The resolver must derive the
	// exact max(min_commit_ts).
	status, commitTS, err := engine.ResolveLock("b")
	if err != nil {
		t.Fatal(err)
	}
	if status != TxnCommitted {
		t.Fatalf("status = %v, want committed", status)
	}
	if commitTS != maxMin {
		t.Fatalf("commit_ts = %d, want max min_commit_ts %d", commitTS, maxMin)
	}
	for _, key := range []string{"a", "b", "c"} {
		if got := mustGet(t, engine, key); string(got) != map[string]string{"a": "A", "b": "B", "c": "C"}[key] {
			t.Fatalf("%s = %q", key, got)
		}
	}
}

func TestReadConcurrentResolve(t *testing.T) {
	engine := NewMemoryEngine(8, WithTTL(time.Hour))
	injected := false
	engine.faultHook = func(point FaultPoint, key string) error {
		if point == FaultAfterPrimaryCommit && !injected {
			injected = true
			return errors.New("crash")
		}
		return nil
	}

	txn, _ := engine.Begin()
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	if err := txn.Commit(); err == nil {
		t.Fatal("expected injected crash")
	}
	engine.faultHook = nil

	const readers = 24
	var wg sync.WaitGroup
	errCh := make(chan error, readers*2)
	for i := 0; i < readers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for _, key := range []string{"a", "b"} {
				value, ok, err := engine.Get(key)
				if err != nil {
					errCh <- err
					return
				}
				if !ok || string(value) != map[string]string{"a": "A", "b": "B"}[key] {
					errCh <- fmt.Errorf("%s = (%q,%v)", key, value, ok)
					return
				}
			}
		}()
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		t.Fatal(err)
	}
}

func TestAsyncExpiredIncompleteRollsBack(t *testing.T) {
	clock := NewManualClock(time.Unix(300, 0))
	engine := NewMemoryEngine(3, WithTTL(time.Second), WithClock(clock))
	injected := false
	engine.faultHook = func(point FaultPoint, key string) error {
		if point == FaultAfterLockWrite && key == "b" && !injected {
			injected = true
			return errors.New("crash during prewrite")
		}
		return nil
	}

	txn, _ := engine.Begin()
	txn.SetAsyncCommit(true)
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	_ = txn.Set("c", []byte("C"))
	if err := txn.Prewrite("a"); err == nil {
		t.Fatal("expected injected prewrite failure")
	}

	engine.faultHook = nil
	clock.Advance(2 * time.Second)
	status, _, err := engine.ResolveLock("a")
	if err != nil {
		t.Fatal(err)
	}
	if status != TxnRolledBack {
		t.Fatalf("status = %v, want rolled back", status)
	}
	for _, key := range []string{"a", "b", "c"} {
		if _, ok, err := engine.Get(key); err != nil || ok {
			t.Fatalf("%s visible after rollback: ok=%v err=%v", key, ok, err)
		}
	}
}

func TestAsyncExpiredCompleteStillCommits(t *testing.T) {
	clock := NewManualClock(time.Unix(400, 0))
	engine := NewMemoryEngine(3, WithTTL(time.Second), WithClock(clock))

	txn, _ := engine.Begin()
	txn.SetAsyncCommit(true)
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	clock.Advance(2 * time.Second)

	// Completion of every prewrite lock is the async commit decision point.
	// Expiry must not turn a complete async transaction into a rollback.
	if got := mustGet(t, engine, "b"); string(got) != "B" {
		t.Fatalf("b = %q, want B", got)
	}
}

func TestAsyncRecoversWhenPrimaryLockAndRecordAreLost(t *testing.T) {
	engine := NewMemoryEngine(5, WithTTL(time.Hour))

	txn, _ := engine.Begin()
	txn.SetAsyncCommit(true)
	_ = txn.Set("a", []byte("A"))
	_ = txn.Set("b", []byte("B"))
	_ = txn.Set("c", []byte("C"))
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	var maxMin uint64
	for _, key := range []string{"a", "b", "c"} {
		lock, _, _ := engine.readLockLocked(key)
		maxMin = MaxUint64(maxMin, lock.MinCommitTS)
	}

	// Simulate loss of the primary lock after all prewrites, before the
	// coordinator records a primary commit.  A secondary must reconstruct the
	// decision from the complete secondary set.
	if err := engine.store.Delete(CFLock, []byte("a")); err != nil {
		t.Fatal(err)
	}
	status, commitTS, err := engine.ResolveLock("b")
	if err != nil {
		t.Fatal(err)
	}
	if status != TxnCommitted || commitTS != maxMin {
		t.Fatalf("status=%v commit_ts=%d, want committed at %d", status, commitTS, maxMin)
	}
	for _, key := range []string{"a", "b", "c"} {
		if got := mustGet(t, engine, key); string(got) != map[string]string{"a": "A", "b": "B", "c": "C"}[key] {
			t.Fatalf("%s = %q", key, got)
		}
	}
}

func TestReadWaitsForLiveLock(t *testing.T) {
	engine := NewMemoryEngine(2, WithTTL(time.Hour), WithLockWait(2*time.Second))

	writer, _ := engine.Begin()
	_ = writer.Set("a", []byte("after-wait"))
	if err := writer.Prewrite("a"); err != nil {
		t.Fatal(err)
	}

	type result struct {
		value []byte
		ok    bool
		err   error
	}
	done := make(chan result, 1)
	go func() {
		value, ok, err := engine.Get("a")
		done <- result{value: value, ok: ok, err: err}
	}()

	time.Sleep(15 * time.Millisecond)
	if err := writer.Commit(); err != nil {
		t.Fatal(err)
	}
	got := <-done
	if got.err != nil {
		t.Fatal(got.err)
	}
	// The reader's snapshot predates the commit, so waiting must not admit a
	// version whose commit_ts is greater than the reader's start_ts.
	if got.ok {
		t.Fatalf("reader saw %q from a later commit", got.value)
	}
}

func TestRestartRecoversTSOFromStorage(t *testing.T) {
	store := NewMemoryStore(3)
	first := NewEngine(store, WithTTL(time.Hour))
	if err := first.Put("a", []byte("A")); err != nil {
		t.Fatal(err)
	}

	second := NewEngine(store, WithTTL(time.Hour))
	value, ok, err := second.Get("a")
	if err != nil || !ok || string(value) != "A" {
		t.Fatalf("after restart: value=%q ok=%v err=%v", value, ok, err)
	}
	txn, _ := second.Begin()
	if txn.StartTS() <= first.TSO().Current() {
		t.Fatalf("restarted start_ts %d <= old current %d", txn.StartTS(), first.TSO().Current())
	}
}

func TestTSOIsMonotonic(t *testing.T) {
	tso := NewTSO(41)
	if got := tso.Next(); got != 42 {
		t.Fatalf("next = %d", got)
	}
	tso.Observe(100)
	if got := tso.Next(); got != 101 {
		t.Fatalf("next after observe = %d", got)
	}
}

func mustGet(t *testing.T, engine *Engine, key string) []byte {
	t.Helper()
	value, ok, err := engine.Get(key)
	if err != nil {
		t.Fatalf("get %s: %v", key, err)
	}
	if !ok {
		t.Fatalf("get %s: not found", key)
	}
	return value
}
