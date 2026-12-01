package workqueue

import (
	"context"
	"errors"
	"sync/atomic"
	"testing"
	"time"
)

func TestRunReconcileVirtualBackoffAndForget(t *testing.T) {
	clock := NewVirtualClock(time.Unix(10000, 0))
	q := NewQueue[string](
		WithClock(clock),
		WithBackoff(time.Second, 10*time.Second, 2),
		WithGlobalRateLimit(0, 0),
	)

	var attempts atomic.Int64
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	runDone := make(chan error, 1)
	go func() {
		runDone <- q.RunReconcile(ctx, 1, func(_ context.Context, key string) error {
			if attempts.Add(1) < 3 {
				return errors.New("dependency not ready")
			}
			return nil
		})
	}()

	q.Add("resource")
	waitForCondition(t, 2*time.Second, func() bool { return attempts.Load() == 1 })
	waitForCondition(t, 2*time.Second, func() bool { return q.PendingTimers() == 1 })
	if count := q.FailureCount("resource"); count != 1 {
		t.Fatalf("failure count after first error = %d, want 1", count)
	}

	clock.Advance(time.Second)
	waitForCondition(t, 2*time.Second, func() bool { return attempts.Load() == 2 })
	waitForCondition(t, 2*time.Second, func() bool { return q.PendingTimers() == 1 })
	if count := q.FailureCount("resource"); count != 2 {
		t.Fatalf("failure count after second error = %d, want 2", count)
	}

	clock.Advance(2 * time.Second)
	waitForCondition(t, 2*time.Second, func() bool { return attempts.Load() == 3 })
	waitForCondition(t, 2*time.Second, func() bool { return q.FailureCount("resource") == 0 })

	drainCtx, cancelDrain := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancelDrain()
	if err := q.ShutdownWithDrain(drainCtx); err != nil {
		t.Fatalf("ShutdownWithDrain: %v", err)
	}
	select {
	case err := <-runDone:
		if err != nil {
			t.Fatalf("RunReconcile returned error: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("RunReconcile did not exit")
	}
}
