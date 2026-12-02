package mvcc

import (
	"errors"
	"testing"
	"time"
)

func TestObservedTimestampExcludesCausallyPriorNode(t *testing.T) {
	h := newHarness(t)
	target := h.shards["n2"]
	key := h.keyRoutedTo("n2", "profile")

	// A committed version that is newer than the upcoming reader's readTS.
	writer := h.runner(target.id, 1)
	if err := writer.RunInTxn(func(w *Txn) error {
		return w.Put(key, []byte("written"))
	}); err != nil {
		t.Fatalf("write failed: %v", err)
	}

	// Reader whose read timestamp already dominates the committed version:
	// the captured observed timestamp (the read timestamp) proves the version
	// is causally before the read, so it is visible normally, without any
	// uncertainty error.
	h.manuals["n1"].Advance(10 * time.Millisecond)
	reader := h.runner("n1", 1)
	txn := reader.newAttempt(nil)
	if err := txn.captureObserved(target); err != nil {
		t.Fatalf("capture observed failed: %v", err)
	}
	obs, _ := txn.ObservedTimestamp(target.id)
	if obs != txn.ReadTimestamp() {
		t.Fatalf("observed bound must equal the read timestamp, got %s vs %s", obs, txn.ReadTimestamp())
	}

	// Now a separate transaction captures an observed timestamp, then a later
	// write lands inside its uncertainty window. Because that version did not
	// exist when the observation was captured, the node cannot be excluded and
	// an uncertainty error must fire.
	staleReader := h.runner("n1", 1)
	staleTxn := staleReader.newAttempt(nil)
	h.seedObserved(staleTxn, target.id)
	h.manuals[target.id].Advance(15 * time.Millisecond)
	later := h.runner(target.id, 1)
	if err := later.RunInTxn(func(w *Txn) error {
		return w.Put(key, []byte("later"))
	}); err != nil {
		t.Fatalf("write failed: %v", err)
	}
	_, err := staleTxn.Get(key)
	var uerr *ReadWithinUncertaintyIntervalError
	if !errors.As(err, &uerr) {
		t.Fatalf("stale observed timestamp must not exclude the node, got %v", err)
	}
}

func TestTimestampCacheBlocksOldCommits(t *testing.T) {
	h := newHarness(t)
	key := "balance-1"

	// A reader establishes a snapshot at readTS and populates the cache.
	reader := h.runner("n1", 1)
	readTxn := reader.newAttempt(nil)
	if _, err := readTxn.Get(key); err != nil {
		t.Fatalf("read failed: %v", err)
	}
	readTS := readTxn.ReadTimestamp()

	// A commit strictly after the observed read timestamp is allowed.
	fastWriter := h.runner("n3", 1)
	okTxn := fastWriter.newAttempt(nil)
	if err := okTxn.Put(key, []byte("new")); err != nil {
		t.Fatalf("put failed: %v", err)
	}
	h.manuals["n3"].Advance(50 * time.Millisecond)
	allowedTS := h.clocks["n3"].Now()
	if err := h.cluster.commit(okTxn, allowedTS); err != nil {
		t.Fatalf("commit after readTS must succeed: %v", err)
	}

	// A commit at or below the recorded read timestamp is rejected.
	slowWriter := h.runner("n1", 1)
	badTxn := slowWriter.newAttempt(nil)
	if err := badTxn.Put(key, []byte("stale")); err != nil {
		t.Fatalf("put failed: %v", err)
	}
	err := h.cluster.commit(badTxn, readTS)
	var tooOld *WriteTooOldError
	if !errors.As(err, &tooOld) {
		t.Fatalf("expected WriteTooOldError, got %v", err)
	}
	if !tooOld.ExistingTS.Equal(readTS) {
		t.Fatalf("existing timestamp mismatch: %s != %s", tooOld.ExistingTS, readTS)
	}
	h.cluster.rollback(badTxn)

	// A brand new transaction that reads the key itself may then write it:
	// its own cache entry is ignored while foreign entries are still enforced.
	h.manuals["n1"].Advance(60 * time.Millisecond)
	ownRunner := h.runner("n1", 1)
	if err := ownRunner.RunInTxn(func(txn *Txn) error {
		if _, err := txn.Get(key); err != nil {
			return err
		}
		return txn.Put(key, []byte("self"))
	}); err != nil {
		t.Fatalf("own read-then-write must commit: %v", err)
	}

	if h.cluster.versionCount(key) != 2 {
		t.Fatalf("rejected commit must not create a version, count=%d", h.cluster.versionCount(key))
	}
}

func TestWriteIntentAbortByPriority(t *testing.T) {
	h := newHarness(t)
	key := "lock-1"

	low := h.runner("n1", 1)
	lowTxn := low.newAttempt(nil)
	if err := lowTxn.Put(key, []byte("low")); err != nil {
		t.Fatalf("low put failed: %v", err)
	}

	high := h.runner("n2", 10)
	highTxn := high.newAttempt(nil)
	if err := highTxn.Put(key, []byte("high")); err != nil {
		t.Fatalf("high put failed: %v", err)
	}

	if err := lowTxn.checkAlive(); err == nil {
		t.Fatalf("low-priority txn should have been aborted")
	}
	if err := highTxn.Put("other", []byte("x")); err != nil {
		t.Fatalf("high-priority txn must keep working: %v", err)
	}
	if err := h.cluster.commit(highTxn, h.clocks["n2"].Now()); err != nil {
		t.Fatalf("high-priority commit failed: %v", err)
	}

	value, ok := h.cluster.snapshotReadAt(key, h.clocks["n2"].Now())
	if !ok || string(value) != "high" {
		t.Fatalf("only the high-priority value must survive, got %q (found=%v)", value, ok)
	}

	// A weaker writer that cannot abort the holder gets a retriable conflict.
	holder := h.runner("n3", 10)
	holderTxn := holder.newAttempt(nil)
	if err := holderTxn.Put(key, []byte("held")); err != nil {
		t.Fatalf("holder put failed: %v", err)
	}
	weak := h.runner("n1", 1)
	weakTxn := weak.newAttempt(nil)
	err := weakTxn.Put(key, []byte("weak"))
	var conflict *TransactionConflictError
	if !errors.As(err, &conflict) {
		t.Fatalf("expected TransactionConflictError, got %v", err)
	}
	if !IsRetriable(err) {
		t.Fatalf("intent conflict must be retriable")
	}
}

func TestReadPushesIntentTimestampAndSeesResolution(t *testing.T) {
	h := newHarness(t)
	key := h.keyRoutedTo("n1", "pushed")

	holder := h.runner("n1", 1)
	holderTxn := holder.newAttempt(nil)
	if err := holderTxn.Put(key, []byte("held-value")); err != nil {
		t.Fatalf("holder put failed: %v", err)
	}

	reader := h.runner("n2", 1)
	readTxn := reader.newAttempt(nil)
	readTS := readTxn.ReadTimestamp()

	type readResult struct {
		value []byte
		err   error
	}
	done := make(chan readResult, 1)
	go func() {
		v, err := readTxn.Get(key)
		done <- readResult{value: v, err: err}
	}()

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if !holderTxn.floor().Before(readTS) {
			break
		}
		time.Sleep(time.Millisecond)
	}
	if holderTxn.floor().Before(readTS) {
		t.Fatalf("reader did not push holder floor to %s, floor=%s", readTS, holderTxn.floor())
	}

	select {
	case <-done:
		t.Fatalf("reader must block while the intent is unresolved")
	default:
	}
	commitTS := h.clocks["n1"].Now()
	if err := h.cluster.commit(holderTxn, commitTS); err != nil {
		t.Fatalf("holder commit failed: %v", err)
	}

	select {
	case res := <-done:
		if res.err != nil {
			t.Fatalf("reader failed after resolution: %v", res.err)
		}
		if string(res.value) != "held-value" {
			t.Fatalf("reader should see committed intent value, got %q", res.value)
		}
	case <-time.After(2 * time.Second):
		t.Fatalf("reader was not woken by intent resolution")
	}

	shard := h.shardOf(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	if len(shard.intents) != 0 {
		t.Fatalf("unresolved intents=%d", len(shard.intents))
	}
}

func TestRollbackReleasesIntent(t *testing.T) {
	h := newHarness(t)
	key := "rollback-1"

	r := h.runner("n1", 1)
	txn := r.newAttempt(nil)
	if err := txn.Put(key, []byte("temp")); err != nil {
		t.Fatalf("put failed: %v", err)
	}
	h.cluster.rollback(txn)

	shard := h.shardOf(key)
	shard.mu.Lock()
	intentCount := len(shard.intents)
	shard.mu.Unlock()
	if intentCount != 0 {
		t.Fatalf("rollback must remove intents")
	}
	if _, ok := h.cluster.snapshotReadAt(key, h.clocks["n3"].Now()); ok {
		t.Fatalf("rollback must not create committed versions")
	}
}
