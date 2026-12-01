package workqueue

import (
	"context"
	"fmt"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestQueueHighConcurrencyRace(t *testing.T) {
	q := NewQueue[string](
		WithClock(SystemClock{}),
		WithPriorityLevels(4, 1, 2, 4, 8),
		WithBackoff(time.Millisecond, 10*time.Millisecond, 2),
		WithGlobalRateLimit(10000, 10000),
	)

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var processed atomic.Int64
	var hotActive atomic.Int32
	var hotMaxActive atomic.Int32
	var hotExecutions atomic.Int64
	seen := sync.Map{}

	handler := func(_ context.Context, key string) error {
		processed.Add(1)
		seen.Store(key, struct{}{})

		if key == "hot" {
			current := hotActive.Add(1)
			for {
				peak := hotMaxActive.Load()
				if current <= peak || hotMaxActive.CompareAndSwap(peak, current) {
					break
				}
			}
			defer hotActive.Add(-1)

			runtime.Gosched()
			number := hotExecutions.Add(1)
			if number < 250 {
				q.Add("hot")
			}
		}
		if strings.HasPrefix(key, "rate-") {
			q.Forget(key)
		}
		return nil
	}

	runDone := make(chan error, 1)
	go func() { runDone <- q.Run(ctx, 16, handler) }()

	const producers = 8
	const perProducer = 200
	var producersWG sync.WaitGroup
	for producer := 0; producer < producers; producer++ {
		producersWG.Add(1)
		go func(producer int) {
			defer producersWG.Done()
			for i := 0; i < perProducer; i++ {
				q.Add(fmt.Sprintf("plain-%d-%d", producer, i))
				if i%2 == 0 {
					q.AddWithPriority(fmt.Sprintf("prio-%d-%d", producer, i), i%4)
				}
				if i%3 == 0 {
					q.AddAfter(fmt.Sprintf("after-%d-%d", producer, i),
						time.Duration((i%7)+1)*time.Microsecond)
				}
				if i%5 == 0 {
					q.AddRateLimited(fmt.Sprintf("rate-%d-%d", producer, i))
				}
			}
			q.Add("hot")
		}(producer)
	}
	producersWG.Wait()

	waitForCondition(t, 15*time.Second, func() bool {
		return hotExecutions.Load() >= 250
	})

	drainCtx, cancelDrain := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancelDrain()
	if err := q.ShutdownWithDrain(drainCtx); err != nil {
		t.Fatalf("ShutdownWithDrain: %v", err)
	}
	select {
	case err := <-runDone:
		if err != nil {
			t.Fatalf("Run returned error: %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("Run did not exit after high-concurrency drain")
	}

	if peak := hotMaxActive.Load(); peak != 1 {
		t.Fatalf("hot key peak concurrency = %d, want 1", peak)
	}

	expected := make(map[string]struct{})
	expected["hot"] = struct{}{}
	for producer := 0; producer < producers; producer++ {
		for i := 0; i < perProducer; i++ {
			expected[fmt.Sprintf("plain-%d-%d", producer, i)] = struct{}{}
			if i%2 == 0 {
				expected[fmt.Sprintf("prio-%d-%d", producer, i)] = struct{}{}
			}
			if i%3 == 0 {
				expected[fmt.Sprintf("after-%d-%d", producer, i)] = struct{}{}
			}
			if i%5 == 0 {
				expected[fmt.Sprintf("rate-%d-%d", producer, i)] = struct{}{}
			}
		}
	}

	for key := range expected {
		if _, ok := seen.Load(key); !ok {
			t.Errorf("expected key %q was not reconciled", key)
		}
	}
	if processed.Load() < int64(len(expected)) {
		t.Fatalf("processed = %d, want at least %d", processed.Load(), len(expected))
	}
}
