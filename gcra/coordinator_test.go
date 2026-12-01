package gcra_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestCoordinatorLeaseSettlementAndReplacement(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:      4,
		DefaultLeaseTTL: time.Second,
		MaxBatchTokens:  128,
	})
	cfg := gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5)
	if err := coordinator.UpdateConfig("api", cfg, clock.Now()); err != nil {
		t.Fatal(err)
	}

	first, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID: "edge-1",
		Key:    "api",
		Wanted: 10,
		Now:    clock.Now(),
		TTL:    100 * time.Millisecond,
	})
	if err != nil {
		t.Fatalf("first fetch: %v", err)
	}
	if first.Granted != 10 || first.State != gcra.LeaseActive {
		t.Fatalf("unexpected lease: %+v", first)
	}
	if snapshot := coordinator.KeySnapshot("api"); snapshot.TATNanos != 1_000_000_000 {
		t.Fatalf("TAT after grant 10 = %d, want 1s", snapshot.TATNanos)
	}

	receipt, err := coordinator.ReturnLease(context.Background(), gcra.ReturnRequest{
		Key:      "api",
		LeaseID:  first.ID,
		Consumed: 4,
		Now:      clock.Now().Add(10 * time.Millisecond),
	})
	if err != nil {
		t.Fatalf("return lease: %v", err)
	}
	if receipt.ReleasedTokens != 6 || receipt.State != gcra.LeaseReturned {
		t.Fatalf("unexpected receipt: %+v", receipt)
	}
	if snapshot := coordinator.KeySnapshot("api"); snapshot.TATNanos != 400_000_000 {
		t.Fatalf("TAT after refund 6 = %d, want 400ms", snapshot.TATNanos)
	}

	second, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID:          "edge-1",
		Key:             "api",
		Wanted:          5,
		Now:             clock.Now().Add(20 * time.Millisecond),
		TTL:             100 * time.Millisecond,
		ReplaceLeaseID:  first.ID,
		ReplaceConsumed: 4,
	})
	if err != nil {
		t.Fatalf("fetch after terminal replacement: %v", err)
	}
	if second.ID == first.ID || second.Granted != 5 || second.State != gcra.LeaseActive {
		t.Fatalf("terminal replacement should start a fresh lease, got %+v", second)
	}
	if snapshot := coordinator.KeySnapshot("api"); snapshot.TATNanos != 900_000_000 {
		t.Fatalf("TAT after grant 5 from 400ms base = %d, want 900ms", snapshot.TATNanos)
	}
	if snapshot := coordinator.KeySnapshot("api"); snapshot.ActiveLeases != 1 || snapshot.ActiveGranted != 5 || snapshot.ReturnedLeases != 1 {
		t.Fatalf("ledger snapshot = %+v", snapshot)
	}
}

func TestCoordinatorAtomicActiveLeaseReplacement(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{ShardCount: 2, MaxBatchTokens: 64})
	cfg := gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5)
	if err := coordinator.UpdateConfig("api", cfg, clock.Now()); err != nil {
		t.Fatal(err)
	}
	first, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID: "edge", Key: "api", Wanted: 10, Now: clock.Now(), TTL: time.Second,
	})
	if err != nil {
		t.Fatal(err)
	}
	replacementAt := clock.Now().Add(10 * time.Millisecond)
	second, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID:          "edge",
		Key:             "api",
		Wanted:          5,
		Now:             replacementAt,
		TTL:             time.Second,
		ReplaceLeaseID:  first.ID,
		ReplaceConsumed: 4,
	})
	if err != nil {
		t.Fatalf("atomic replacement: %v", err)
	}
	if second.ID == first.ID || second.Granted != 5 {
		t.Fatalf("unexpected replacement lease: %+v", second)
	}
	snapshot := coordinator.KeySnapshot("api")
	if snapshot.TATNanos != 900_000_000 {
		t.Fatalf("TAT = %d, want 900ms", snapshot.TATNanos)
	}
	if snapshot.ActiveLeases != 1 || snapshot.ActiveGranted != 5 || snapshot.ReturnedLeases != 1 {
		t.Fatalf("ledger after replacement = %+v", snapshot)
	}
}

func TestCoordinatorFetchRateLimitReturnsExactRetryAfter(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.DefaultCoordinatorConfig())
	cfg := gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5)
	if err := coordinator.UpdateConfig("api", cfg, clock.Now()); err != nil {
		t.Fatal(err)
	}

	for i := 0; i < 5; i++ {
		decision, err := coordinator.Consume(context.Background(), "api", 1, clock.Now())
		if err != nil || !decision.Allowed {
			t.Fatalf("warm consume %d: %+v err=%v", i, decision, err)
		}
	}
	_, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID: "edge", Key: "api", Wanted: 1, Now: clock.Now(),
	})
	var rateLimit *gcra.RateLimitError
	if !errors.As(err, &rateLimit) {
		t.Fatalf("expected RateLimitError, got %T %v", err, err)
	}
	if rateLimit.Decision.RetryAfter != 100*time.Millisecond {
		t.Fatalf("RetryAfter = %s, want 100ms", rateLimit.Decision.RetryAfter)
	}
}

func TestCoordinatorExpireDueReturnsUnusedLease(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:     2,
		MaxBatchTokens: 64,
	})
	cfg := gcra.MustConfigFromBurstTokens(100*time.Millisecond, 5)
	if err := coordinator.UpdateConfig("api", cfg, clock.Now()); err != nil {
		t.Fatal(err)
	}
	lease, err := coordinator.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID: "orphan", Key: "api", Wanted: 3, Now: clock.Now(), TTL: 100 * time.Millisecond,
	})
	if err != nil {
		t.Fatal(err)
	}

	clock.Advance(100 * time.Millisecond)
	expired := coordinator.ExpireDue(clock.Now())
	if len(expired) != 1 || expired[0].ID != lease.ID || expired[0].State != gcra.LeaseExpired {
		t.Fatalf("expired = %+v", expired)
	}
	snapshot := coordinator.KeySnapshot("api")
	if snapshot.ExpiredLeases != 1 || snapshot.ActiveLeases != 0 {
		t.Fatalf("snapshot after expiry = %+v", snapshot)
	}
	if snapshot.TATNanos != clock.Now().UnixNano() {
		t.Fatalf("TAT after expiry refund = %d, want now %d", snapshot.TATNanos, clock.Now().UnixNano())
	}
}

func TestCoordinatorShardsAreIndependent(t *testing.T) {
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{ShardCount: 8})
	ctx := context.Background()
	for _, key := range []string{"route-a", "route-b", "route-c"} {
		cfg := gcra.MustConfigFromBurstTokens(time.Millisecond, 100)
		if err := coordinator.UpdateConfig(key, cfg, time.Unix(0, 0)); err != nil {
			t.Fatal(err)
		}
		lease, err := coordinator.FetchLease(ctx, gcra.FetchRequest{
			NodeID: "node", Key: key, Wanted: 10, Now: time.Unix(0, 0),
		})
		if err != nil {
			t.Fatalf("fetch %s: %v", key, err)
		}
		if lease.Shard < 0 || lease.Shard >= 8 {
			t.Fatalf("bad shard %d", lease.Shard)
		}
	}
	stats := coordinator.Stats()
	if stats.Keys != 3 || stats.ActiveLeases != 3 || stats.ActiveGranted != 30 {
		t.Fatalf("stats = %+v", stats)
	}
}
