package gcra_test

import (
	"context"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestMultiNodeConcurrentLeaseRace(t *testing.T) {
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{
		ShardCount:      8,
		DefaultLeaseTTL: 200 * time.Millisecond,
		MaxLeaseTTL:     time.Second,
		MaxBatchTokens:  128,
	})
	key := "concurrent-gateway"
	cfg := gcra.MustConfig(2*time.Millisecond, 200*time.Millisecond)
	if err := coordinator.UpdateConfig(key, cfg, time.Now()); err != nil {
		t.Fatal(err)
	}

	const nodeCount = 8
	const goroutinesPerNode = 4
	const iterations = 40

	nodes := make([]*gcra.Node, nodeCount)
	for i := range nodes {
		nodes[i] = gcra.NewNode(gcra.NodeID(string(rune('a'+i))), coordinator, gcra.NodeOptions{
			LeaseTTL:            200 * time.Millisecond,
			TargetLeaseDuration: 50 * time.Millisecond,
			LowWaterLead:        10 * time.Millisecond,
			MinBatchTokens:      4,
			MaxBatchTokens:      32,
			RateWindow:          100 * time.Millisecond,
			RateBuckets:         5,
			FallbackConfig:      gcra.MustConfig(2*time.Millisecond, 100),
		})
	}

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	start := make(chan struct{})
	var waitGroup sync.WaitGroup
	errCh := make(chan error, nodeCount*goroutinesPerNode)

	for _, node := range nodes {
		for g := 0; g < goroutinesPerNode; g++ {
			waitGroup.Add(1)
			go func(node *gcra.Node) {
				defer waitGroup.Done()
				<-start
				for iteration := 0; iteration < iterations; iteration++ {
					result, err := node.Acquire(ctx, key, 1, time.Now())
					if err != nil {
						errCh <- err
						return
					}
					if !result.Allowed && result.RetryAfter < 0 {
						errCh <- &negativeRetryError{retryAfter: result.RetryAfter}
						return
					}
					if iteration%5 == 0 {
						_ = node.MaybePrefetch(ctx, key, time.Now())
					}
				}
			}(node)
		}
	}

	close(start)
	waitGroup.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Errorf("concurrent node error: %v", err)
		}
	}

	settleNow := time.Now().Add(time.Hour)
	for _, node := range nodes {
		if err := node.ReapExpired(context.Background(), settleNow); err != nil {
			t.Fatalf("concurrent settlement: %v", err)
		}
	}
	coordinator.ExpireDue(settleNow)
	stats := coordinator.Stats()
	if stats.ActiveLeases != 0 || stats.ActiveGranted != 0 {
		t.Fatalf("concurrent ledger not settled: %+v", stats)
	}
	if stats.ReturnedLeases+stats.ExpiredLeases < nodeCount {
		t.Fatalf("expected lease lifecycle records, stats=%+v", stats)
	}
}

type negativeRetryError struct {
	retryAfter time.Duration
}

func (e *negativeRetryError) Error() string {
	return "negative Retry-After: " + e.retryAfter.String()
}
