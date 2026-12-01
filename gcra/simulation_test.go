package gcra_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

type simulationMetrics struct {
	allowed         int64
	leaseAllowed    int64
	fallbackAllowed int64
	rejected        int64
	networkFetchErr int64
	centralRetry    int64
}

func TestVirtualClockMultiNodeClusterBoundAndRecovery(t *testing.T) {
	const (
		nodeCount       = 8
		duration        = 10 * time.Second
		step            = 5 * time.Millisecond
		centralInterval = 10 * time.Millisecond
		centralBurst    = 5
		leaseTTL        = 250 * time.Millisecond
		minBatch        = 8
		maxBatch        = 64
		demandInterval  = 10 * time.Millisecond
	)

	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:      nodeCount,
		DefaultLeaseTTL: leaseTTL,
		MaxLeaseTTL:     time.Second,
		MaxBatchTokens:  256,
	})
	centralConfig := gcra.MustConfigFromBurstTokens(centralInterval, centralBurst)
	key := "gateway:api"
	if err := coordinator.UpdateConfig(key, centralConfig, clock.Now()); err != nil {
		t.Fatal(err)
	}
	fetcher := newFaultFetcher(coordinator)

	nodes := make([]*gcra.Node, nodeCount)
	metrics := make([]simulationMetrics, nodeCount)
	for i := range nodes {
		// Static per-node fail-safe share: N * fallback interval equals the
		// central emission interval in aggregate. Each fallback has zero
		// tolerance, so its immediate burst is one token per node.
		fallbackConfig, err := gcra.ClusterFallbackConfig(centralConfig, nodeCount, 1)
		if err != nil {
			t.Fatalf("cluster fallback config: %v", err)
		}
		nodes[i] = gcra.NewNode(gcra.NodeID(fmt.Sprintf("edge-%02d", i)), fetcher, gcra.NodeOptions{
			Clock:               clock,
			LeaseTTL:            leaseTTL,
			TargetLeaseDuration: 100 * time.Millisecond,
			LowWaterLead:        25 * time.Millisecond,
			MinBatchTokens:      minBatch,
			MaxBatchTokens:      maxBatch,
			RateWindow:          time.Second,
			RateBuckets:         10,
			FallbackConfig:      fallbackConfig,
		})
	}

	ctx := context.Background()
	networkDown := func(now time.Duration) bool {
		return (now >= 2*time.Second && now < 4*time.Second) ||
			(now >= 7*time.Second && now < 7500*time.Millisecond)
	}

	var clusterAllowed int64
	var clusterLeaseAllowed int64
	var clusterFallbackAllowed int64
	var clusterRejected int64
	var maxObservedBoundExcess int64
	order := make([]int, nodeCount)
	for i := range order {
		order[i] = i
	}
	rng := rand.New(rand.NewSource(0x5EED_20261202))

	for elapsed := time.Duration(0); elapsed <= duration; elapsed += step {
		clock.Set(time.Unix(0, elapsed.Nanoseconds()))
		now := clock.Now()
		fetcher.SetDown(networkDown(elapsed))

		rng.Shuffle(nodeCount, func(i, j int) { order[i], order[j] = order[j], order[i] })
		for _, i := range order {
			node := nodes[i]
			if err := node.MaybePrefetch(ctx, key, now); err != nil {
				if fetcher.IsDown() {
					metrics[i].networkFetchErr++
				} else {
					var rateLimit *gcra.RateLimitError
					if errors.As(err, &rateLimit) {
						metrics[i].centralRetry++
					} else {
						t.Fatalf("node %d prefetch at %s: %v", i, elapsed, err)
					}
				}
			}

			if elapsed%demandInterval == 0 {
				result, err := node.Acquire(ctx, key, 1, now)
				if err != nil {
					t.Fatalf("node %d acquire at %s: %v", i, elapsed, err)
				}
				if result.Allowed {
					metrics[i].allowed++
					clusterAllowed++
					switch result.Source {
					case gcra.SourceLease:
						metrics[i].leaseAllowed++
						clusterLeaseAllowed++
					case gcra.SourceFallback:
						metrics[i].fallbackAllowed++
						clusterFallbackAllowed++
					default:
						t.Fatalf("allowed result without source: %+v", result)
					}
				} else {
					metrics[i].rejected++
					clusterRejected++
					if result.RetryAfter < 0 {
						t.Fatalf("negative RetryAfter at %s: %s", elapsed, result.RetryAfter)
					}
				}
			}

			if elapsed%(50*time.Millisecond) == 0 {
				if err := node.ReapKey(ctx, key, now); err != nil && !fetcher.IsDown() {
					t.Fatalf("node %d reap at %s: %v", i, elapsed, err)
				}
			}
		}

		// Conservative cluster bound for this configuration:
		// standard GCRA count through elapsed plus one maximum outstanding
		// batch per node and one fallback burst token per node.
		theoretical := int64(centralBurst) + int64(elapsed/centralInterval)
		boundedPrefetchError := int64(nodeCount*maxBatch + nodeCount)
		bound := theoretical + boundedPrefetchError
		if clusterAllowed > bound {
			excess := clusterAllowed - bound
			if excess > maxObservedBoundExcess {
				maxObservedBoundExcess = excess
			}
			t.Fatalf("cluster allowed %d exceeds theoretical %d + bounded error %d at %s",
				clusterAllowed, theoretical, boundedPrefetchError, elapsed)
		}
	}

	// Settle every node lease after the simulation window. The focused
	// TestNodeOfflineFallbackExpiryReturnAndRecovery covers explicit partition
	// recovery; this cluster run exercises recovery inside both outages.
	fetcher.SetDown(false)
	settleNow := duration + time.Second
	clock.Set(time.Unix(0, settleNow.Nanoseconds()))
	for _, node := range nodes {
		if err := node.ReapExpired(ctx, clock.Now()); err != nil {
			t.Fatalf("final lease settlement: %v", err)
		}
	}
	if expired := coordinator.ExpireDue(clock.Now()); len(expired) != 0 {
		t.Fatalf("expected all node leases to settle, central expired %d", len(expired))
	}

	if clusterLeaseAllowed == 0 {
		t.Fatal("expected lease-sourced admissions")
	}
	if clusterFallbackAllowed == 0 {
		t.Fatal("expected fail-safe fallback admissions during partitions")
	}
	if clusterRejected == 0 {
		t.Fatal("expected overload rejections under 8x aggregate demand")
	}

	snapshot := coordinator.KeySnapshot(key)
	if snapshot.Config.EmissionInterval != centralInterval {
		t.Fatalf("central config changed unexpectedly: %+v", snapshot.Config)
	}
	stats := coordinator.Stats()
	if stats.ActiveLeases != 0 || stats.ActiveGranted != 0 {
		t.Fatalf("ledger not settled after simulation: %+v", stats)
	}

	t.Logf("cluster allowed=%d lease=%d fallback=%d rejected=%d", clusterAllowed, clusterLeaseAllowed, clusterFallbackAllowed, clusterRejected)
	for i, m := range metrics {
		t.Logf("node %02d: %+v", i, m)
	}
	t.Logf("final coordinator snapshot=%+v stats=%+v maxExcess=%d", snapshot, stats, maxObservedBoundExcess)
}

func TestVirtualClockHotConfigTransitionUnderClusterTraffic(t *testing.T) {
	clock := gcra.NewFakeClock(time.Unix(0, 0))
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{ShardCount: 4, MaxBatchTokens: 128})
	key := "hot-key"
	initial := gcra.MustConfigFromBurstTokens(50*time.Millisecond, 4)
	if err := coordinator.UpdateConfig(key, initial, clock.Now()); err != nil {
		t.Fatal(err)
	}
	fetcher := newFaultFetcher(coordinator)
	node := gcra.NewNode("hot-node", fetcher, gcra.NodeOptions{
		Clock:               clock,
		LeaseTTL:            200 * time.Millisecond,
		TargetLeaseDuration: 100 * time.Millisecond,
		LowWaterLead:        20 * time.Millisecond,
		MinBatchTokens:      4,
		MaxBatchTokens:      32,
		RateWindow:          500 * time.Millisecond,
		RateBuckets:         5,
		FallbackConfig:      gcra.MustConfig(200*time.Millisecond, 1),
	})
	ctx := context.Background()

	updates := map[time.Duration]gcra.Config{
		500 * time.Millisecond:  gcra.MustConfigFromBurstTokens(10*time.Millisecond, 8),
		1200 * time.Millisecond: gcra.MustConfigFromBurstTokens(5*time.Millisecond, 3),
		1800 * time.Millisecond: gcra.MustConfigFromBurstTokens(25*time.Millisecond, 6),
	}

	var allowed int
	var rejected int
	for elapsed := time.Duration(0); elapsed <= 2500*time.Millisecond; elapsed += 5 * time.Millisecond {
		clock.Set(time.Unix(0, elapsed.Nanoseconds()))
		if cfg, ok := updates[elapsed]; ok {
			if err := coordinator.UpdateConfig(key, cfg, clock.Now()); err != nil {
				t.Fatalf("hot update at %s: %v", elapsed, err)
			}
			snapshot := coordinator.KeySnapshot(key)
			if snapshot.TATNanos < clock.Now().UnixNano() {
				t.Fatalf("TAT negative relative to now after update at %s", elapsed)
			}
		}
		if err := node.MaybePrefetch(ctx, key, clock.Now()); err != nil {
			var rateLimit *gcra.RateLimitError
			if !errors.As(err, &rateLimit) {
				t.Fatalf("prefetch at %s: %v", elapsed, err)
			}
		}
		if elapsed%10*time.Millisecond == 0 {
			result, err := node.Acquire(ctx, key, 1, clock.Now())
			if err != nil {
				t.Fatalf("acquire at %s: %v", elapsed, err)
			}
			if result.Allowed {
				allowed++
			} else {
				rejected++
				if result.RetryAfter < 0 {
					t.Fatalf("negative retry at %s", elapsed)
				}
			}
		}
		if elapsed%25*time.Millisecond == 0 {
			_ = node.ReapKey(ctx, key, clock.Now())
		}
	}

	if allowed == 0 || rejected == 0 {
		t.Fatalf("expected mixed allowed/rejected traffic, allowed=%d rejected=%d", allowed, rejected)
	}
	snapshot := coordinator.KeySnapshot(key)
	if snapshot.Config.EmissionInterval != 25*time.Millisecond {
		t.Fatalf("final interval = %s, want 25ms", snapshot.Config.EmissionInterval)
	}
	t.Logf("hot transition allowed=%d rejected=%d finalTAT=%s", allowed, rejected, snapshot.TAT)
}
