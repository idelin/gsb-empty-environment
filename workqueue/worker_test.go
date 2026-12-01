package workqueue

import (
	"context"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

func TestWorkersSerializeSameKeyAndDirtyRequeue(t *testing.T) {
	q := NewQueue[string]()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var executions atomic.Int64
	var active atomic.Int32
	var maxActive atomic.Int32
	started := make(chan struct{})
	release := make(chan struct{})
	secondDone := make(chan struct{})
	var startOnce sync.Once
	var secondOnce sync.Once

	handler := func(_ context.Context, key string) error {
		number := executions.Add(1)
		current := active.Add(1)
		for {
			peak := maxActive.Load()
			if current <= peak || maxActive.CompareAndSwap(peak, current) {
				break
			}
		}
		defer active.Add(-1)

		if number == 1 {
			startOnce.Do(func() { close(started) })
			<-release
			q.Add(key)
			q.Add(key)
		}
		if number == 2 {
			secondOnce.Do(func() { close(secondDone) })
		}
		return nil
	}

	runDone := make(chan error, 1)
	go func() { runDone <- q.Run(ctx, 4, handler) }()

	q.Add("hot")
	select {
	case <-started:
	case <-time.After(2 * time.Second):
		t.Fatal("first reconcile did not start")
	}

	q.Add("hot")
	q.Add("hot")
	close(release)

	select {
	case <-secondDone:
	case <-time.After(2 * time.Second):
		t.Fatal("dirty requeue did not run")
	}

	waitForCondition(t, 2*time.Second, func() bool {
		return executions.Load() == 2 && q.Stats().Dones == 2
	})
	if peak := maxActive.Load(); peak != 1 {
		t.Fatalf("max concurrent executions for hot key = %d, want 1", peak)
	}
	if stats := q.Stats(); stats.DirtyRequeues != 1 {
		t.Fatalf("DirtyRequeues = %d, want 1", stats.DirtyRequeues)
	}

	drainCtx, cancelDrain := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancelDrain()
	if err := q.ShutdownWithDrain(drainCtx); err != nil {
		t.Fatalf("ShutdownWithDrain: %v", err)
	}
	select {
	case err := <-runDone:
		if err != nil {
			t.Fatalf("Run returned error: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Run did not exit after drain")
	}
	if executions.Load() != 2 {
		t.Fatalf("total hot executions = %d, want exactly 2", executions.Load())
	}
}

func TestShutdownWithDrainDoesNotLoseEvents(t *testing.T) {
	q := NewQueue[string]()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var received atomic.Int64
	seen := sync.Map{}
	runDone := make(chan error, 1)
	go func() {
		runDone <- q.Run(ctx, 8, func(_ context.Context, key string) error {
			received.Add(1)
			seen.Store(key, struct{}{})
			return nil
		})
	}()

	const total = 2000
	for i := 0; i < total; i++ {
		q.Add(fmt.Sprintf("key-%04d", i))
	}

	drainCtx, cancelDrain := context.WithTimeout(context.Background(), 10*time.Second)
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
		t.Fatal("Run did not exit after drain")
	}

	if got := received.Load(); got != total {
		t.Fatalf("processed events = %d, want %d", got, total)
	}
	for i := 0; i < total; i++ {
		key := fmt.Sprintf("key-%04d", i)
		if _, ok := seen.Load(key); !ok {
			t.Fatalf("event %s was not processed", key)
		}
	}
}

func TestShutdownWithDrainFlushesPendingVirtualTimers(t *testing.T) {
	clock := NewVirtualClock(time.Unix(5000, 0))
	q := NewQueue[string](WithClock(clock))

	var received atomic.Int64
	runDone := make(chan error, 1)
	go func() {
		runDone <- q.Run(context.Background(), 2, func(_ context.Context, key string) error {
			received.Add(1)
			return nil
		})
	}()

	q.AddAfter("scheduled", time.Hour)
	q.Add("immediate")

	drainCtx, cancelDrain := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancelDrain()
	if err := q.ShutdownWithDrain(drainCtx); err != nil {
		t.Fatalf("ShutdownWithDrain: %v", err)
	}
	select {
	case err := <-runDone:
		if err != nil {
			t.Fatalf("Run returned error: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Run did not exit after drain")
	}
	if got := received.Load(); got != 2 {
		t.Fatalf("processed events = %d, want 2", got)
	}
}
