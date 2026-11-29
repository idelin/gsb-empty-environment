package cassandra

import (
	"context"
	"testing"
	"time"
)

func TestSpeculativeRetryHedgesAndDeduplicates(t *testing.T) {
	coordinator, _ := newTestCoordinator(t, RealClock{}, SpeculativeRetryPolicy{
		HedgeAfter: 25 * time.Millisecond,
		MaxHedges:  2,
	})
	ctx := context.Background()
	key := "hedged-key"
	replicas, err := coordinator.replicas(key)
	if err != nil {
		t.Fatal(err)
	}

	mutation := Mutation{Key: key, Cells: map[string]Cell{
		"c": {Timestamp: 1, Value: []byte("same")},
	}}
	for _, address := range replicas {
		if err := coordinator.Transport().Write(ctx, address, mutation); err != nil {
			t.Fatal(err)
		}
	}

	// QUORUM contacts four replicas. One contacted node is slow enough to
	// trip the 25ms hedge threshold but not the 150ms read ceiling, while a
	// fifth, initially uncontacted node is the true 200ms tail that the hedge
	// would otherwise wait for on a slower coordinator.
	latencies := map[string]time.Duration{
		replicas[1]: 60 * time.Millisecond,
		replicas[4]: 200 * time.Millisecond,
	}
	before := map[string]int{}
	for _, address := range replicas {
		before[address] = coordinator.Transport().RequestCount(address)
	}
	coordinator.Transport().SetLatencyHook(func(address string) time.Duration {
		if delay, ok := latencies[address]; ok {
			return delay
		}
		return time.Millisecond
	})

	start := time.Now()
	result, err := coordinator.Read(ctx, QUORUM, key)
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("hedged read: %v", err)
	}
	if !result.Hedged {
		t.Fatal("read should have issued speculative hedges")
	}
	if elapsed >= 150*time.Millisecond {
		t.Fatalf("hedge should beat the slow tail, read took %v", elapsed)
	}
	if string(result.Row["c"].Value) != "same" {
		t.Fatalf("unexpected merged value %q", result.Row["c"].Value)
	}

	// Each extra hedge must target a distinct uncontacted replica: no
	// replica receives more than one request per read phase.
	for _, address := range replicas {
		issued := coordinator.Transport().RequestCount(address) - before[address]
		if issued > 1 {
			t.Fatalf("replica %s received %d requests, hedges must not double-hit", address, issued)
		}
	}

	// No address appears twice in the deduplicated ack set.
	seen := map[string]bool{}
	for _, address := range result.Acks {
		if seen[address] {
			t.Fatalf("duplicate replica %s counted in read acks", address)
		}
		seen[address] = true
	}
}

func TestGatherReadsDeduplicatesByAddress(t *testing.T) {
	coordinator, _ := newTestCoordinator(t, RealClock{}, SpeculativeRetryPolicy{})
	ctx := context.Background()
	key := "dedup-key"
	replicas, err := coordinator.replicas(key)
	if err != nil {
		t.Fatal(err)
	}
	mutation := Mutation{Key: key, Cells: map[string]Cell{
		"c": {Timestamp: 1, Value: []byte("v")},
	}}
	for _, address := range replicas {
		if err := coordinator.Transport().Write(ctx, address, mutation); err != nil {
			t.Fatal(err)
		}
	}

	// Issue the same replica twice inside one gather, as a hedge and an
	// original would look when both eventually answer.
	items := []readItem{
		{address: replicas[0], digest: false},
		{address: replicas[0], digest: false, hedged: true},
		{address: replicas[1], digest: true},
	}
	responses, _ := coordinator.gatherReads(ctx, key, replicas, items, len(items)+1)
	if len(responses) != 2 {
		t.Fatalf("responses must be deduplicated by address, got %d", len(responses))
	}
	// The first arrival for an address wins; the duplicate hedged request is
	// discarded rather than counted as a second replica response.
	if len(responses) != len(items)-1 {
		t.Fatalf("one duplicate must collapse: items=%d responses=%d", len(items), len(responses))
	}
	if _, ok := responses[replicas[0]]; !ok {
		t.Fatal("primary replica response missing")
	}
	if _, ok := responses[replicas[1]]; !ok {
		t.Fatal("digest replica response missing")
	}
}
