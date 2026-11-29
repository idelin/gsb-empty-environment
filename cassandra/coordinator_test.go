package cassandra

import (
	"context"
	"errors"
	"testing"
	"time"
)

func addresses(topology *Topology) []string {
	nodes := topology.Nodes()
	out := make([]string, len(nodes))
	for i, node := range nodes {
		out[i] = node.Address
	}
	return out
}

func newTestCoordinator(t *testing.T, clock Clock, hedge SpeculativeRetryPolicy) (*Coordinator, *Topology) {
	t.Helper()
	topology := testTopology(t)
	transport := NewTransport(clock, addresses(topology))
	coordinator, err := NewCoordinator(Config{
		Topology:     topology,
		RF:           map[string]int{"dc1": 3, "dc2": 3},
		LocalDC:      "dc1",
		Transport:    transport,
		ReadTimeout:  time.Second,
		WriteTimeout: time.Second,
		Hedge:        hedge,
		Clock:        clock,
	})
	if err != nil {
		t.Fatalf("NewCoordinator: %v", err)
	}
	return coordinator, topology
}

func TestWriteEachQuorumRejectsShortDatacenter(t *testing.T) {
	coordinator, topology := newTestCoordinator(t, RealClock{}, SpeculativeRetryPolicy{})
	ctx := context.Background()

	// dc2 can contribute only one vote; dc1 is fully available.
	coordinator.MarkNodeDown("dc2-b")
	coordinator.MarkNodeDown("dc2-c")

	mutation := Mutation{Key: "k", Cells: map[string]Cell{
		"c": {Timestamp: 10, Value: []byte("v")},
	}}
	result, err := coordinator.Write(ctx, EACH_QUORUM, mutation)
	var consistencyErr *ConsistencyError
	if !errors.As(err, &consistencyErr) {
		t.Fatalf("expected ConsistencyError, got %v", err)
	}
	if consistencyErr.PerDCAchieved["dc2"] != 1 || consistencyErr.PerDCRequired["dc2"] != 2 {
		t.Fatalf("dc2 must report 1/2 votes, got %+v", consistencyErr)
	}
	if len(result.Acks) != 4 {
		t.Fatalf("three dc1 + one dc2 ack expected, got %d", len(result.Acks))
	}

	// QUORUM across the whole replica set still succeeds because the surplus
	// dc1 votes count toward the global majority.
	if _, err := coordinator.Write(ctx, QUORUM, mutation); err != nil {
		t.Fatalf("global QUORUM should tolerate the short dc2: %v", err)
	}

	// EACH_QUORUM with both datacenters at quorum must succeed.
	coordinator.MarkNodeUp(ctx, "dc2-b")
	coordinator.MarkNodeUp(ctx, "dc2-c")
	if _, err := coordinator.Write(ctx, EACH_QUORUM, mutation); err != nil {
		t.Fatalf("healthy cluster must satisfy EACH_QUORUM: %v", err)
	}
	_ = topology
}

func TestEqualTimestampTombstoneWinsMerge(t *testing.T) {
	coordinator, topology := newTestCoordinator(t, RealClock{}, SpeculativeRetryPolicy{})
	ctx := context.Background()
	key := "user-42"
	replicas, err := topology.ReplicasFor(key, map[string]int{"dc1": 3, "dc2": 3})
	if err != nil {
		t.Fatal(err)
	}

	// Split the replicas: half hold a live write, half a tombstone, all at
	// the same timestamp.
	live := Mutation{Key: key, Cells: map[string]Cell{
		"email": {Timestamp: 100, Value: []byte("ghost@example.com")},
	}}
	tombstone := Mutation{Key: key, Cells: map[string]Cell{
		"email": {Timestamp: 100, IsTombstone: true},
	}}
	for i, address := range replicas {
		mutation := live
		if i%2 == 0 {
			mutation = tombstone
		}
		if err := coordinator.Transport().Write(ctx, address, mutation); err != nil {
			t.Fatalf("seed %s: %v", address, err)
		}
	}

	result, err := coordinator.Read(ctx, ALL, key)
	if err != nil {
		t.Fatalf("Read: %v", err)
	}
	if !result.DigestMismatch {
		t.Fatal("conflicting replicas must trigger digest mismatch repair")
	}
	cell, ok := result.Row["email"]
	if !ok || !cell.IsTombstone {
		t.Fatalf("equal-timestamp tombstone must win, got %+v", cell)
	}

	// Blocking repair converged every replica onto the tombstone.
	for _, address := range replicas {
		got := coordinator.Transport().Snapshot(address, key)["email"]
		if !got.IsTombstone {
			t.Fatalf("replica %s was not repaired to the tombstone: %+v", address, got)
		}
	}
}

func TestBlockingReadRepairIsMonotonic(t *testing.T) {
	coordinator, topology := newTestCoordinator(t, RealClock{}, SpeculativeRetryPolicy{})
	ctx := context.Background()
	key := "order-7"
	replicas, err := topology.ReplicasFor(key, map[string]int{"dc1": 3, "dc2": 3})
	if err != nil {
		t.Fatal(err)
	}

	fresh := Mutation{Key: key, Cells: map[string]Cell{
		"status": {Timestamp: 20, Value: []byte("shipped")},
	}}
	stale := Mutation{Key: key, Cells: map[string]Cell{
		"status": {Timestamp: 10, Value: []byte("pending")},
	}}

	// One replica is current; every other replica is stale.
	if err := coordinator.Transport().Write(ctx, replicas[0], fresh); err != nil {
		t.Fatal(err)
	}
	for _, address := range replicas[1:] {
		if err := coordinator.Transport().Write(ctx, address, stale); err != nil {
			t.Fatal(err)
		}
	}

	start := time.Now()
	result, err := coordinator.Read(ctx, ALL, key)
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("Read: %v", err)
	}
	if string(result.Row["status"].Value) != "shipped" {
		t.Fatalf("merged read must return newest value, got %q", result.Row["status"].Value)
	}
	if len(result.Repaired) != len(replicas)-1 {
		t.Fatalf("expected %d repaired replicas, got %v", len(replicas)-1, result.Repaired)
	}

	// The read only returns after the repair acks are durable: every replica
	// must already be converged, so no later read can observe the stale value.
	for _, address := range replicas {
		cell := coordinator.Transport().Snapshot(address, key)["status"]
		if cell.Timestamp != 20 || string(cell.Value) != "shipped" {
			t.Fatalf("replica %s still stale immediately after read (%v): %+v",
				address, elapsed, cell)
		}
	}

	// Repeat several times at different CLs; monotonicity must hold forever.
	for _, cl := range []ConsistencyLevel{ONE, QUORUM, LOCAL_QUORUM, EACH_QUORUM, ALL} {
		again, err := coordinator.Read(ctx, cl, key)
		if err != nil {
			t.Fatalf("repeat read %s: %v", cl, err)
		}
		if again.DigestMismatch {
			t.Fatalf("%s read after repair must not detect a mismatch", cl)
		}
		if string(again.Row["status"].Value) != "shipped" {
			t.Fatalf("%s read regressed: %q", cl, again.Row["status"].Value)
		}
	}
}

func TestHintLifecycleAndNoResurrection(t *testing.T) {
	clock := NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	topology := testTopology(t)
	transport := NewTransport(clock, addresses(topology))
	hints := NewHintManager(clock, 3*time.Hour, 10*time.Hour, 0)
	coordinator, err := NewCoordinator(Config{
		Topology:     topology,
		RF:           map[string]int{"dc1": 3, "dc2": 3},
		LocalDC:      "dc1",
		Transport:    transport,
		Hints:        hints,
		ReadTimeout:  time.Second,
		WriteTimeout: time.Second,
		Clock:        clock,
	})
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	key := "profile-9"
	replicas, err := topology.ReplicasFor(key, map[string]int{"dc1": 3, "dc2": 3})
	if err != nil {
		t.Fatal(err)
	}
	target := replicas[0]

	// Target goes down; a quorum write succeeds and buffers a fresh hint.
	coordinator.MarkNodeDown(target)
	live := Mutation{Key: key, Cells: map[string]Cell{
		"name": {Timestamp: 10, Value: []byte("alive")},
	}}
	writeResult, err := coordinator.Write(ctx, QUORUM, live)
	if err != nil {
		t.Fatalf("quorum write with one down node: %v", err)
	}
	if hints.PendingCount(target) != 1 {
		t.Fatalf("one hint expected, got %d", hints.PendingCount(target))
	}
	if len(writeResult.Hinted) != 1 {
		t.Fatalf("write result must report hinted target: %+v", writeResult)
	}

	// After max_hint_window the coordinator stops recording hints.
	clock.Advance(3*time.Hour + time.Minute)
	later := Mutation{Key: key, Cells: map[string]Cell{
		"name": {Timestamp: 20, Value: []byte("updated")},
	}}
	lateResult, err := coordinator.Write(ctx, QUORUM, later)
	if err != nil {
		t.Fatalf("write must still reach quorum: %v", err)
	}
	if hints.PendingCount(target) != 1 {
		t.Fatalf("no new hint allowed after window, pending=%d", hints.PendingCount(target))
	}
	if !errors.Is(lateResult.HintErrors[target], ErrHintWindowExpired) {
		t.Fatalf("late write must report window expiry, got %v", lateResult.HintErrors)
	}

	// A tombstone deletes the row and ages past gc_grace while the target is
	// still down, so its tombstone has effectively been compacted away.
	tombstone := Mutation{Key: key, Cells: map[string]Cell{
		"name": {Timestamp: 30, IsTombstone: true},
	}}
	if _, err := coordinator.Write(ctx, QUORUM, tombstone); err != nil {
		t.Fatalf("tombstone write: %v", err)
	}
	clock.Advance(10*time.Hour + time.Minute)

	// Node recovers: replay must skip the stale hint instead of resurrecting
	// the deleted live value.
	replay, err := coordinator.MarkNodeUp(ctx, target)
	if err != nil {
		t.Fatalf("MarkNodeUp: %v", err)
	}
	if replay.SkippedExpired != 1 || replay.Replayed != 0 {
		t.Fatalf("stale hint must be skipped, got %+v", replay)
	}

	// Seed the recovered node directly with the surviving tombstone to model
	// the quorum repair path; the skipped hint must never overwrite it.
	if err := transport.Write(ctx, target, tombstone); err != nil {
		t.Fatal(err)
	}
	readResult, err := coordinator.Read(ctx, QUORUM, key)
	if err != nil {
		t.Fatalf("read after recovery: %v", err)
	}
	cell := readResult.Row["name"]
	if !cell.IsTombstone || cell.Timestamp != 30 {
		t.Fatalf("deleted data must not resurrect: %+v", cell)
	}
}
