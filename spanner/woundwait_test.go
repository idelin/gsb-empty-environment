package spanner

import (
	"errors"
	"testing"
)

// TestWoundWaitBreaksCrossShardDeadlock sets up the classic cross-shard
// deadlock cycle: T1 (older) holds A@s1 and wants B@s2, T2 (younger) holds
// B@s2 and wants A@s1. Wound-Wait must let the older transaction wound the
// younger one instead of deadlocking.
func TestWoundWaitBreaksCrossShardDeadlock(t *testing.T) {
	clock := NewVirtualClock(0, 0)
	db, _ := newTestDB(clock, "s1", "s2")
	db.Route = routeBy(map[string]string{"a": "s1", "b": "s2"})

	t1 := db.Begin() // older (smaller ID)
	t2 := db.Begin() // younger

	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set a: %v", err)
	}
	if err := t2.Set("b", "2"); err != nil {
		t.Fatalf("t2.Set b: %v", err)
	}

	// T2 (younger) requests A held by T1 (older): it must wait.
	t2SetDone := make(chan error, 1)
	go func() { t2SetDone <- t2.Set("a", "x") }()
	mustBlock(t, t2SetDone, "younger txn must wait for older lock holder")

	// T1 (older) requests B held by T2 (younger): T1 wounds T2.
	if err := t1.Set("b", "1"); err != nil {
		t.Fatalf("older txn must wound younger holder, got %v", err)
	}
	if err := mustReceive(t, t2SetDone, "wounded t2.Set"); !errors.Is(err, ErrTxnAborted) {
		t.Fatalf("wounded t2.Set = %v, want ErrTxnAborted", err)
	}

	// T1 commits across both shards.
	commitDone := make(chan error, 1)
	go func() { commitDone <- t1.Commit() }()
	if err := advanceUntilDone(clock, commitDone); err != nil {
		t.Fatalf("t1.Commit: %v", err)
	}

	// The wounded T2 cannot commit.
	if err := t2.Commit(); !errors.Is(err, ErrTxnAborted) {
		t.Fatalf("t2.Commit = %v, want ErrTxnAborted", err)
	}

	got := db.SnapshotRead(clock.Now().Earliest, "a", "b")
	if got["a"] != "1" || got["b"] != "1" {
		t.Fatalf("final state = %v, want a=1 b=1 (T1 won)", got)
	}
}

// TestWoundWaitYoungerWaitsThenProceeds verifies that a younger transaction
// simply waits (instead of aborting) when the older holder is not itself
// blocked, and proceeds once the older transaction commits.
func TestWoundWaitYoungerWaitsThenProceeds(t *testing.T) {
	clock := NewVirtualClock(0, 0)
	db, _ := newTestDB(clock, "s1")

	t1 := db.Begin() // older
	t2 := db.Begin() // younger

	if err := t1.Set("k", "old"); err != nil {
		t.Fatalf("t1.Set: %v", err)
	}

	setDone := make(chan error, 1)
	go func() { setDone <- t2.Set("k", "new") }()
	mustBlock(t, setDone, "younger txn waits for older holder")

	commitDone := make(chan error, 1)
	go func() { commitDone <- t1.Commit() }()
	if err := advanceUntilDone(clock, commitDone); err != nil {
		t.Fatalf("t1.Commit: %v", err)
	}

	// Once T1 releases the lock, T2's Set unblocks and T2 commits.
	if err := mustReceive(t, setDone, "t2.Set after t1 commit"); err != nil {
		t.Fatalf("t2.Set: %v", err)
	}
	commit2Done := make(chan error, 1)
	go func() { commit2Done <- t2.Commit() }()
	if err := advanceUntilDone(clock, commit2Done); err != nil {
		t.Fatalf("t2.Commit: %v", err)
	}

	if got := db.SnapshotRead(clock.Now().Earliest, "k"); got["k"] != "new" {
		t.Fatalf("final value = %q, want %q", got["k"], "new")
	}
}
