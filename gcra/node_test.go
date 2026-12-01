package gcra_test

import (
	"context"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestNodeAdaptiveBatchSizeFollowsRecentRate(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:     2,
		MaxBatchTokens: 256,
	})
	central := gcra.MustConfig(time.Millisecond, 10*time.Second)
	if err := coordinator.UpdateConfig("adaptive", central, clock.Now()); err != nil {
		t.Fatal(err)
	}
	node := gcra.NewNode("edge-adaptive", coordinator, gcra.NodeOptions{
		Clock:               clock,
		LeaseTTL:            time.Second,
		TargetLeaseDuration: time.Second,
		LowWaterLead:        100 * time.Millisecond,
		MinBatchTokens:      4,
		MaxBatchTokens:      64,
		RateWindow:          time.Second,
		RateBuckets:         10,
		FallbackConfig:      gcra.MustConfig(100*time.Millisecond, 1),
	})
	ctx := context.Background()
	now := clock.Now()

	for i := 0; i < 25; i++ {
		if err := node.Prefetch(ctx, "adaptive", now); err != nil {
			t.Fatalf("prefetch %d: %v", i, err)
		}
		result, err := node.Acquire(ctx, "adaptive", 4, now)
		if err != nil || !result.Allowed || result.Source != gcra.SourceLease {
			t.Fatalf("acquire %d: result=%+v err=%v", i, result, err)
		}
	}

	if err := node.Prefetch(ctx, "adaptive", now); err != nil {
		t.Fatal(err)
	}
	snapshot := node.Snapshot("adaptive", now)
	if snapshot.LastWantedBatch != 64 {
		t.Fatalf("high-rate batch = %d, want capped 64", snapshot.LastWantedBatch)
	}
	if snapshot.EstimatedRatePerSecond < 100 {
		t.Fatalf("estimated rate = %d/s, want at least 100", snapshot.EstimatedRatePerSecond)
	}
	if snapshot.TotalLeaseAdmitted != 100 {
		t.Fatalf("lease admitted = %d, want 100", snapshot.TotalLeaseAdmitted)
	}

	clock.Advance(2 * time.Second)
	if err := node.Prefetch(ctx, "adaptive", clock.Now()); err != nil {
		t.Fatal(err)
	}
	snapshot = node.Snapshot("adaptive", clock.Now())
	if snapshot.LastWantedBatch != 4 {
		t.Fatalf("idle batch = %d, want minimum 4", snapshot.LastWantedBatch)
	}
	if snapshot.EstimatedRatePerSecond != 0 {
		t.Fatalf("idle rate = %d/s, want 0", snapshot.EstimatedRatePerSecond)
	}
}

func TestNodeOfflineFallbackExpiryReturnAndRecovery(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:      2,
		DefaultLeaseTTL: 500 * time.Millisecond,
		MaxBatchTokens:  64,
	})
	central := gcra.MustConfig(10*time.Millisecond, 40*time.Millisecond)
	if err := coordinator.UpdateConfig("edge-key", central, clock.Now()); err != nil {
		t.Fatal(err)
	}
	fetcher := newFaultFetcher(coordinator)
	fallback := gcra.MustConfig(100*time.Millisecond, 1)
	node := gcra.NewNode("edge-offline", fetcher, gcra.NodeOptions{
		Clock:               clock,
		LeaseTTL:            500 * time.Millisecond,
		TargetLeaseDuration: 100 * time.Millisecond,
		LowWaterLead:        25 * time.Millisecond,
		MinBatchTokens:      4,
		MaxBatchTokens:      16,
		RateWindow:          time.Second,
		RateBuckets:         10,
		FallbackConfig:      fallback,
	})
	ctx := context.Background()
	key := "edge-key"

	if err := node.Prefetch(ctx, key, clock.Now()); err != nil {
		t.Fatalf("warm prefetch: %v", err)
	}
	for i := 0; i < 3; i++ {
		result, err := node.Acquire(ctx, key, 1, clock.Now())
		if err != nil || !result.Allowed || result.Source != gcra.SourceLease {
			t.Fatalf("warm acquire %d: %+v err=%v", i, result, err)
		}
	}
	clock.Advance(100 * time.Millisecond)
	result, err := node.Acquire(ctx, key, 1, clock.Now())
	if err != nil || !result.Allowed || result.Source != gcra.SourceLease {
		t.Fatalf("final lease acquire: %+v err=%v", result, err)
	}

	fetcher.SetDown(true)
	clock.Advance(500 * time.Millisecond)
	if err := node.ReapKey(ctx, key, clock.Now()); err == nil {
		t.Fatal("expired return during outage must fail")
	}
	snapshot := node.Snapshot(key, clock.Now())
	if snapshot.LeaseID == "" || snapshot.LeaseRemaining != 0 || snapshot.LeaseConsumed != 4 {
		t.Fatalf("expired lease snapshot before recovery = %+v", snapshot)
	}

	var fallbackAdmitted int64
	for _, offset := range []time.Duration{0, 100 * time.Millisecond, 200 * time.Millisecond, 300 * time.Millisecond} {
		now := clock.Now().Add(offset)
		result, err := node.Acquire(ctx, key, 1, now)
		if err != nil {
			t.Fatalf("fallback acquire at %s: %v", offset, err)
		}
		if !result.Allowed || result.Source != gcra.SourceFallback || !result.Degraded {
			t.Fatalf("offline acquire at %s = %+v", offset, result)
		}
		fallbackAdmitted += result.Tokens
	}
	if fallbackAdmitted != 4 {
		t.Fatalf("fallback admitted = %d, want 4", fallbackAdmitted)
	}

	fetcher.SetDown(false)
	recoveryNow := clock.Now().Add(400 * time.Millisecond)
	clock.Set(recoveryNow)
	if err := node.ReapKey(ctx, key, clock.Now()); err != nil {
		t.Fatalf("settle expired lease after recovery: %v", err)
	}
	if err := node.Prefetch(ctx, key, clock.Now()); err != nil {
		t.Fatalf("recovery prefetch: %v", err)
	}
	result, err = node.Acquire(ctx, key, 1, clock.Now())
	if err != nil || !result.Allowed || result.Source != gcra.SourceLease || result.Degraded {
		t.Fatalf("post-recovery acquire = %+v err=%v", result, err)
	}
	snapshot = node.Snapshot(key, clock.Now())
	if snapshot.Degraded {
		t.Fatal("node should leave degraded mode after successful fetch")
	}
	if snapshot.TotalFallbackAdmitted != 4 {
		t.Fatalf("total fallback = %d, want 4", snapshot.TotalFallbackAdmitted)
	}
}
