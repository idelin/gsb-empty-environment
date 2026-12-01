package workqueue

import (
	"context"
	"fmt"
	"testing"
	"time"
)

func TestAddCoalescesAndPreservesFIFO(t *testing.T) {
	q := NewQueue[string]()

	q.Add("a")
	q.Add("a")
	q.Add("a")
	if got := q.Len(); got != 1 {
		t.Fatalf("Len after duplicate Adds = %d, want 1", got)
	}
	if stats := q.Stats(); stats.Coalesced != 2 {
		t.Fatalf("Coalesced = %d, want 2", stats.Coalesced)
	}

	key, ok := q.Get()
	if !ok || key != "a" {
		t.Fatalf("Get = %q, %v; want a, true", key, ok)
	}
	if q.Executing() != 1 {
		t.Fatalf("Executing = %d, want 1", q.Executing())
	}
	q.Done("a")
	if q.Executing() != 0 {
		t.Fatalf("Executing after Done = %d, want 0", q.Executing())
	}

	q.Add("b")
	q.Add("c")
	for _, want := range []string{"b", "c"} {
		got, ok := q.Get()
		if !ok || got != want {
			t.Fatalf("Get = %q, %v; want %q", got, ok, want)
		}
		q.Done(got)
	}
}

func TestDirtyAddDuringExecutionRequeuesOnce(t *testing.T) {
	q := NewQueue[string]()
	q.Add("resource")

	key, ok := q.Get()
	if !ok || key != "resource" {
		t.Fatalf("initial Get = %q, %v", key, ok)
	}

	q.Add("resource")
	q.Add("resource")
	if q.Len() != 0 {
		t.Fatalf("queue Len while executing = %d, want 0", q.Len())
	}

	q.Done("resource")
	if got := q.Len(); got != 1 {
		t.Fatalf("Len after dirty Done = %d, want 1", got)
	}
	stats := q.Stats()
	if stats.DirtyMarks != 2 || stats.DirtyRequeues != 1 {
		t.Fatalf("dirty marks/requeues = %d/%d, want 2/1", stats.DirtyMarks, stats.DirtyRequeues)
	}

	key, ok = q.Get()
	if !ok || key != "resource" {
		t.Fatalf("dirty requeue Get = %q, %v", key, ok)
	}
	q.Done("resource")
	if stats := q.Stats(); stats.DirtyRequeues != 1 {
		t.Fatalf("DirtyRequeues after second Done = %d, want 1", stats.DirtyRequeues)
	}
}

func TestPriorityOrderAndWeightedAntiStarvation(t *testing.T) {
	q := NewQueue[string](WithPriorityLevels(3, 1, 10, 10))

	q.AddWithPriority("low", PriorityLow)
	for i := 0; i < 100; i++ {
		q.AddWithPriority(fmt.Sprintf("high-%03d", i), PriorityHigh)
	}

	for i := 0; i < 5; i++ {
		key, priority, ok := q.GetWithPriority()
		if !ok || priority != PriorityHigh || key != fmt.Sprintf("high-%03d", i) {
			t.Fatalf("pick %d = %q p%d ok=%v; want high-%03d high", i, key, priority, ok, i)
		}
		q.Done(key)
	}

	key, priority, ok := q.GetWithPriority()
	if !ok || key != "low" || priority != PriorityLow {
		t.Fatalf("sixth pick = %q p%d ok=%v; want low low", key, priority, ok)
	}
	q.Done(key)
}

func TestExplicitPriorityMovesQueuedKey(t *testing.T) {
	q := NewQueue[string]()
	q.Add("key")
	q.AddWithPriority("key", PriorityHigh)

	if got := q.PriorityLen(PriorityHigh); got != 1 {
		t.Fatalf("high length = %d, want 1", got)
	}
	if got := q.PriorityLen(PriorityNormal); got != 0 {
		t.Fatalf("normal length = %d, want 0", got)
	}

	key, priority, ok := q.GetWithPriority()
	if !ok || key != "key" || priority != PriorityHigh {
		t.Fatalf("GetWithPriority = %q p%d ok=%v", key, priority, ok)
	}
	q.Done(key)
}

func TestVirtualClockAddAfter(t *testing.T) {
	clock := NewVirtualClock(time.Unix(1000, 0))
	q := NewQueue[string](WithClock(clock))

	q.AddAfter("delayed", time.Second)
	if q.Len() != 0 || q.PendingTimers() != 1 {
		t.Fatalf("before deadline: Len=%d timers=%d", q.Len(), q.PendingTimers())
	}

	clock.Advance(999 * time.Millisecond)
	if q.Len() != 0 {
		t.Fatal("key fired before deadline")
	}
	clock.Advance(time.Millisecond)
	if q.Len() != 1 {
		t.Fatalf("after deadline Len = %d, want 1", q.Len())
	}

	key, ok := q.Get()
	if !ok || key != "delayed" {
		t.Fatalf("Get = %q, %v", key, ok)
	}
	q.Done(key)
}

func TestVirtualClockRateLimitedUsesMaximumDelay(t *testing.T) {
	clock := NewVirtualClock(time.Unix(2000, 0))
	q := NewQueue[string](
		WithClock(clock),
		WithBackoff(10*time.Millisecond, 100*time.Millisecond, 2),
		WithGlobalRateLimit(1, 1),
	)

	q.AddRateLimited("key")
	clock.Advance(10 * time.Millisecond)
	if q.Len() != 1 {
		t.Fatalf("first rate-limited Len = %d, want 1", q.Len())
	}
	key, ok := q.Get()
	if !ok || key != "key" {
		t.Fatalf("first Get = %q, %v", key, ok)
	}
	q.Done(key)

	q.AddRateLimited("key")
	deadline, ok := clock.NextDeadline()
	if !ok {
		t.Fatal("missing rate-limit timer")
	}
	wantDeadline := clock.Now().Add(990 * time.Millisecond)
	if !deadline.Equal(wantDeadline) {
		t.Fatalf("rate timer deadline = %v, want %v (bucket dominates backoff)", deadline, wantDeadline)
	}

	clock.Advance(989 * time.Millisecond)
	if q.Len() != 0 {
		t.Fatal("second rate-limited key fired too early")
	}
	clock.Advance(time.Millisecond)
	if q.Len() != 1 {
		t.Fatalf("second rate-limited Len = %d, want 1", q.Len())
	}

	q.Forget("key")
	if got := q.FailureCount("key"); got != 0 {
		t.Fatalf("FailureCount after Forget = %d, want 0", got)
	}
}

func TestVirtualClockDebounceResetsTimer(t *testing.T) {
	clock := NewVirtualClock(time.Unix(3000, 0))
	q := NewQueue[string](WithClock(clock))

	q.AddDebounced("key", 100*time.Millisecond)
	clock.Advance(50 * time.Millisecond)
	q.AddDebounced("key", 100*time.Millisecond)
	if q.PendingTimers() != 1 || clock.PendingCount() != 1 {
		t.Fatalf("pending queue/clock timers = %d/%d, want 1/1", q.PendingTimers(), clock.PendingCount())
	}

	clock.Advance(99 * time.Millisecond)
	if q.Len() != 0 {
		t.Fatal("debounced key fired before quiet period completed")
	}
	clock.Advance(time.Millisecond)
	if q.Len() != 1 {
		t.Fatalf("debounced Len = %d, want 1", q.Len())
	}
}

func TestShutdownWithoutWorkers(t *testing.T) {
	q := NewQueue[string]()
	q.Shutdown()
	if key, ok := q.Get(); ok {
		t.Fatalf("Get after Shutdown = %q, true; want false", key)
	}

	q2 := NewQueue[string]()
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	if err := q2.ShutdownWithDrain(ctx); err != nil {
		t.Fatalf("empty ShutdownWithDrain: %v", err)
	}
}
