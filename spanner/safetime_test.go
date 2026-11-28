package spanner

import "testing"

// TestSafeTimePinnedByPrepared verifies that a prepared 2PC transaction pins
// t_safe at s_prepare - 1, that snapshot reads above t_safe block (never
// observing a dirty snapshot the prepared transaction could overwrite), and
// that the commit advances t_safe and unblocks the readers.
func TestSafeTimePinnedByPrepared(t *testing.T) {
	clock := NewVirtualClock(100, 5)
	db, _ := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})

	prepared := make(chan struct{})
	release := make(chan struct{})
	db.Hooks.AfterPrepare = func(uint64) {
		close(prepared)
		<-release
	}

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t1.Set("b", "2"); err != nil {
		t.Fatalf("t1.Set b: %v", err)
	}
	commitDone := make(chan error, 1)
	go func() { commitDone <- t1.Commit() }()
	<-prepared // both participants are now prepared

	// s_prepare = max(s_max, TT.now().Latest) + 1 = 105 + 1 = 106 on both
	// shards, so t_safe must be pinned at 105 even after the clock moves.
	clock.Advance(100) // now=200, earliest=195
	if got := db.Shard("s1").SafeTime(); got != 105 {
		t.Fatalf("s1 t_safe = %d, want 105 (pinned at s_prepare-1)", got)
	}
	if got := db.Shard("s2").SafeTime(); got != 105 {
		t.Fatalf("s2 t_safe = %d, want 105 (pinned at s_prepare-1)", got)
	}

	// A snapshot read at s_read = 150 > t_safe must block: the prepared
	// transaction could still commit at a timestamp <= 150.
	readDone := make(chan map[string]string, 1)
	go func() { readDone <- db.SnapshotRead(150, "a", "b") }()
	mustBlock(t, readDone, "snapshot read above pinned t_safe")

	// A snapshot read at s_read = 105 <= t_safe proceeds immediately and
	// sees nothing (no committed versions yet).
	if got := db.SnapshotRead(105, "a", "b"); len(got) != 0 {
		t.Fatalf("read at t_safe must not see uncommitted data, got %v", got)
	}

	// Let the commit through. s_commit = max(106, latest=205, 107) = 205.
	close(release)
	if err := advanceUntilDone(clock, commitDone); err != nil { // pushes earliest past 205
		t.Fatalf("t1.Commit: %v", err)
	}

	// The blocked reader unblocks once t_safe advances past 150, and it
	// must NOT see the writes (they committed at 205 > 150): no dirty
	// snapshot was ever returned.
	got := mustReceive(t, readDone, "blocked snapshot read")
	if len(got) != 0 {
		t.Fatalf("snapshot at 150 must not contain writes committed at 205, got %v", got)
	}

	// A read at 210 sees the committed values.
	got = db.SnapshotRead(210, "a", "b")
	if got["a"] != "1" || got["b"] != "2" {
		t.Fatalf("snapshot at 210 = %v, want a=1 b=2", got)
	}
}

// TestSafeTimeAdvancedByAbort verifies that aborting a prepared transaction
// un-pins t_safe and unblocks waiting snapshot readers without exposing any
// of the aborted writes.
func TestSafeTimeAdvancedByAbort(t *testing.T) {
	clock := NewVirtualClock(100, 5)
	db, _ := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})

	prepared := make(chan struct{})
	release := make(chan struct{})
	db.Hooks.AfterPrepare = func(uint64) {
		close(prepared)
		<-release
	}

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t1.Set("b", "2"); err != nil {
		t.Fatalf("t1.Set b: %v", err)
	}
	commitDone := make(chan error, 1)
	go func() { commitDone <- t1.Commit() }()
	<-prepared

	clock.Advance(100) // earliest=195, t_safe pinned at 105
	readDone := make(chan map[string]string, 1)
	go func() { readDone <- db.SnapshotRead(150, "a") }()
	mustBlock(t, readDone, "snapshot read pinned by prepared txn")

	// Abort the prepared transaction on both participants, then let the
	// (now doomed) commit attempt finish.
	if err := db.Shard("s1").Abort(t1.ID()); err != nil {
		t.Fatalf("abort s1: %v", err)
	}
	if err := db.Shard("s2").Abort(t1.ID()); err != nil {
		t.Fatalf("abort s2: %v", err)
	}
	close(release)
	// The commit attempt still performs Commit Wait before it can observe
	// the abort, so keep the clock moving.
	if err := advanceUntilDone(clock, commitDone); err == nil {
		t.Fatalf("commit of an aborted transaction must fail")
	}

	// t_safe is no longer pinned; the reader unblocks and sees nothing.
	got := mustReceive(t, readDone, "snapshot read after abort")
	if len(got) != 0 {
		t.Fatalf("aborted writes must never be visible, got %v", got)
	}
	if got := db.Shard("s1").SafeTime(); got < 195 {
		t.Fatalf("t_safe = %d after abort, want >= 195", got)
	}
}
