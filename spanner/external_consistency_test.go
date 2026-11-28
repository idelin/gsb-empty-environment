package spanner

import (
	"testing"
	"time"
)

// TestCommitWaitExternalConsistency verifies that under a large uncertainty
// interval a commit is not acknowledged until TT.now().Earliest > s_commit,
// and that a transaction starting after the commit returns is guaranteed to
// observe the committed write (external consistency).
func TestCommitWaitExternalConsistency(t *testing.T) {
	clock := NewVirtualClock(1000, 10) // uncertainty interval is 20 wide
	db, _ := newTestDB(clock, "s1")

	t1 := db.Begin()
	if err := t1.Set("k", "v1"); err != nil {
		t.Fatalf("t1.Set: %v", err)
	}
	commitDone := make(chan error, 1)
	go func() { commitDone <- t1.Commit() }()

	// s_commit = max(s_max+1, TT.now().Latest) = 1010; earliest = 990, so
	// the commit must be parked in Commit Wait.
	mustBlock(t, commitDone, "commit before earliest > s_commit")

	clock.Advance(15) // now=1015, earliest=1005 <= 1010: still waiting
	mustBlock(t, commitDone, "commit with earliest == 1005 <= s_commit")

	clock.Advance(10) // now=1025, earliest=1015 > 1010: Commit Wait ends
	if err := mustReceive(t, commitDone, "t1.Commit"); err != nil {
		t.Fatalf("t1.Commit: %v", err)
	}

	// T2 starts strictly after T1's commit was acknowledged.
	sRead := clock.Now().Latest // 1035
	readDone := make(chan map[string]string, 1)
	go func() { readDone <- db.SnapshotRead(sRead, "k") }()

	// t_safe = min(t_paxos_safe = max(1015, 1010), t_tm_safe = +inf) = 1015
	// which is below sRead, so the snapshot read must wait for safe time.
	mustBlock(t, readDone, "snapshot read ahead of t_safe")

	clock.Advance(20) // now=1045, earliest=1035 >= sRead
	got := mustReceive(t, readDone, "snapshot read after t_safe advanced")
	if got["k"] != "v1" {
		t.Fatalf("T2 must observe T1's committed write, got %q", got["k"])
	}
}

// TestSingleShardFastPath verifies the single-shard commit timestamp rule
// s_commit = max(s_max+1, TT.now().Latest) and monotonic s_max growth.
func TestSingleShardFastPath(t *testing.T) {
	clock := NewVirtualClock(500, 5)
	db, _ := newTestDB(clock, "s1")
	shard := db.Shard("s1")

	t1 := db.Begin()
	if err := t1.Set("a", "1"); err != nil {
		t.Fatalf("t1.Set: %v", err)
	}
	done := make(chan error, 1)
	go func() { done <- t1.Commit() }()
	// Wait until the commit timestamp is assigned (s_max is set before
	// Commit Wait), without moving the clock: s_commit must be exactly
	// max(0+1, 505) = 505.
	waitFor(t, func() bool { return shard.SMax() == 505 })
	mustBlock(t, done, "commit parked in Commit Wait")
	if err := advanceUntilDone(clock, done); err != nil {
		t.Fatalf("t1.Commit: %v", err)
	}
	if got := shard.SMax(); got != 505 {
		t.Fatalf("s_max = %d, want 505", got)
	}

	// A second commit must pick a strictly larger timestamp:
	// s_commit >= max(505+1, TT.now().Latest) > 505.
	t2 := db.Begin()
	if err := t2.Set("b", "2"); err != nil {
		t.Fatalf("t2.Set: %v", err)
	}
	done2 := make(chan error, 1)
	go func() { done2 <- t2.Commit() }()
	waitFor(t, func() bool { return shard.SMax() > 505 })
	sCommit2 := shard.SMax()
	if err := advanceUntilDone(clock, done2); err != nil {
		t.Fatalf("t2.Commit: %v", err)
	}
	if got := shard.SMax(); got != sCommit2 {
		t.Fatalf("s_max = %d, want %d (monotonic commit timestamps)", got, sCommit2)
	}
}

// waitFor polls cond until it holds or the deadline passes.
func waitFor(t *testing.T, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for !cond() {
		if time.Now().After(deadline) {
			t.Fatalf("condition not met within deadline")
		}
		time.Sleep(time.Millisecond)
	}
}
