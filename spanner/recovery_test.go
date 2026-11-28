package spanner

import (
	"errors"
	"testing"
)

// TestCoordinatorCrashAfterCommitDecision crashes the coordinator after the
// commit decision is durable but before Commit Wait / the Commit broadcast.
// Recovery must replay the commit idempotently on the prepared participants.
func TestCoordinatorCrashAfterCommitDecision(t *testing.T) {
	clock := NewVirtualClock(1000, 10)
	db, _ := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})
	db.Hooks.AfterCommitDecision = func(uint64) { db.Crash() }

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t1.Set("b", "2"); err != nil {
		t.Fatalf("t1.Set b: %v", err)
	}
	if err := t1.Commit(); !errors.Is(err, ErrCoordinatorCrash) {
		t.Fatalf("t1.Commit = %v, want ErrCoordinatorCrash", err)
	}

	// Participants are left prepared (in-doubt), pinning t_safe.
	st, ok := db.Shard("s1").TxnStatus(t1.ID())
	if !ok || st.State != StatePrepared {
		t.Fatalf("s1 txn status = %+v, want prepared", st)
	}
	// s_prepare = 1011, s_commit = max(1011, 1010, 1012) = 1012.
	if st.PrepareTS != 1011 {
		t.Fatalf("s_prepare = %d, want 1011", st.PrepareTS)
	}

	// Recovery re-broadcasts the durable commit decision after Commit Wait.
	recoverDone := make(chan error, 1)
	go func() { recoverDone <- db.Recover() }()
	if err := advanceUntilDone(clock, recoverDone); err != nil { // pushes earliest past 1012
		t.Fatalf("Recover: %v", err)
	}

	for _, sid := range []string{"s1", "s2"} {
		st, _ := db.Shard(sid).TxnStatus(t1.ID())
		if st.State != StateCommitted || st.CommitTS != 1012 {
			t.Fatalf("%s txn status = %+v, want committed @1012", sid, st)
		}
	}
	clock.Advance(20) // let t_safe move past the commit
	got := db.SnapshotRead(clock.Now().Earliest, "a", "b")
	if got["a"] != "1" || got["b"] != "2" {
		t.Fatalf("recovered commit must be visible, got %v", got)
	}

	// Replaying the same commit is a harmless no-op; a conflicting replay
	// is rejected.
	if err := db.Shard("s1").Commit(t1.ID(), 1012); err != nil {
		t.Fatalf("idempotent commit replay: %v", err)
	}
	if err := db.Shard("s1").Commit(t1.ID(), 9999); !errors.Is(err, ErrCommitTSMismatch) {
		t.Fatalf("conflicting commit replay = %v, want ErrCommitTSMismatch", err)
	}
}

// TestCoordinatorCrashBeforeDecisionAbort verifies that a transaction whose
// coordinator crashed after Prepare but before any decision is aborted by
// recovery, un-pinning t_safe and never exposing its writes.
func TestCoordinatorCrashBeforeDecisionAbort(t *testing.T) {
	clock := NewVirtualClock(1000, 10)
	db, _ := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})
	db.Hooks.AfterPrepare = func(uint64) { db.Crash() }

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t1.Set("b", "2"); err != nil {
		t.Fatalf("t1.Set b: %v", err)
	}
	if err := t1.Commit(); !errors.Is(err, ErrCoordinatorCrash) {
		t.Fatalf("t1.Commit = %v, want ErrCoordinatorCrash", err)
	}

	if err := db.Recover(); err != nil {
		t.Fatalf("Recover: %v", err)
	}
	for _, sid := range []string{"s1", "s2"} {
		st, _ := db.Shard(sid).TxnStatus(t1.ID())
		if st.State != StateAborted {
			t.Fatalf("%s txn status = %+v, want aborted", sid, st)
		}
	}
	clock.Advance(50)
	if got := db.SnapshotRead(clock.Now().Earliest, "a", "b"); len(got) != 0 {
		t.Fatalf("aborted transaction must leave no writes, got %v", got)
	}
}

// TestParticipantRestartRecovery restarts a participant (new Shard over the
// same StableLog) while its transaction is prepared: the prepared state,
// locks and t_safe pinning survive, and the recovered coordinator can still
// drive the transaction to commit.
func TestParticipantRestartRecovery(t *testing.T) {
	clock := NewVirtualClock(1000, 10)
	db, logs := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})
	db.Hooks.AfterCommitDecision = func(uint64) { db.Crash() }

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t1.Set("b", "2"); err != nil {
		t.Fatalf("t1.Set b: %v", err)
	}
	if err := t1.Commit(); !errors.Is(err, ErrCoordinatorCrash) {
		t.Fatalf("t1.Commit = %v, want ErrCoordinatorCrash", err)
	}

	// Restart participant s1 from its stable log.
	s1Restarted := NewShard("s1", clock, logs["s1"])
	db.AddShard(s1Restarted)

	st, ok := s1Restarted.TxnStatus(t1.ID())
	if !ok || st.State != StatePrepared || st.PrepareTS != 1011 {
		t.Fatalf("restarted s1 txn status = %+v (ok=%v), want prepared @1011", st, ok)
	}
	// t_safe is pinned again at s_prepare - 1 = 1010.
	clock.Advance(100) // earliest=1090, far past 1010
	if got := s1Restarted.SafeTime(); got != 1010 {
		t.Fatalf("restarted s1 t_safe = %d, want 1010 (pinned)", got)
	}
	// The recovered write lock still excludes conflicting transactions.
	t2 := db.Begin()
	setDone := make(chan error, 1)
	go func() { setDone <- t2.Set("a", "x") }()
	mustBlock(t, setDone, "lock of recovered prepared txn must exclude others")

	// Coordinator recovery commits the in-doubt transaction on the
	// restarted participant.
	if err := db.Recover(); err != nil {
		t.Fatalf("Recover: %v", err)
	}
	st, _ = s1Restarted.TxnStatus(t1.ID())
	if st.State != StateCommitted || st.CommitTS != 1012 {
		t.Fatalf("restarted s1 txn status = %+v, want committed @1012", st)
	}

	// The lock is released by the commit; t2 (younger) may proceed now.
	if err := mustReceive(t, setDone, "t2.Set after recovery"); err != nil {
		t.Fatalf("t2.Set: %v", err)
	}
	t2.Abort()

	got := db.SnapshotRead(clock.Now().Earliest, "a", "b")
	if got["a"] != "1" || got["b"] != "2" {
		t.Fatalf("committed writes must survive participant restart, got %v", got)
	}
}

// TestIdempotentCommitAbort exercises participant-level idempotency of the
// recovery primitives.
func TestIdempotentCommitAbort(t *testing.T) {
	clock := NewVirtualClock(0, 0)
	log := NewStableLog()
	s := NewShard("s", clock, log)

	if _, err := s.Prepare(1, map[string]string{"k": "v"}); err != nil {
		t.Fatalf("Prepare: %v", err)
	}
	if err := s.Commit(1, 10); err != nil {
		t.Fatalf("Commit: %v", err)
	}
	if err := s.Commit(1, 10); err != nil {
		t.Fatalf("Commit replay: %v", err)
	}
	if err := s.Abort(1); !errors.Is(err, ErrTxnCommitted) {
		t.Fatalf("Abort after commit = %v, want ErrTxnCommitted", err)
	}

	if _, err := s.Prepare(2, map[string]string{"k": "w"}); err != nil {
		t.Fatalf("Prepare 2: %v", err)
	}
	if err := s.Abort(2); err != nil {
		t.Fatalf("Abort: %v", err)
	}
	if err := s.Abort(2); err != nil {
		t.Fatalf("Abort replay: %v", err)
	}
	if err := s.Commit(2, 20); !errors.Is(err, ErrTxnAborted) {
		t.Fatalf("Commit after abort = %v, want ErrTxnAborted", err)
	}
	if err := s.Commit(999, 1); !errors.Is(err, ErrTxnNotFound) {
		t.Fatalf("Commit of unknown txn = %v, want ErrTxnNotFound", err)
	}

	clock.Advance(100)
	if got := s.SnapshotRead(50, []string{"k"}); got["k"] != "v" {
		t.Fatalf("k = %q, want %q (aborted write invisible)", got["k"], "v")
	}
}
