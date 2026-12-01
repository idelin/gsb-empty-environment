package workqueue

import (
	"reflect"
	"sync"
	"testing"
	"time"
)

func TestVirtualClockFiresDeadlinesInOrder(t *testing.T) {
	clock := NewVirtualClock(time.Unix(1000, 0))

	var mu sync.Mutex
	var order []int
	clock.AfterFunc(time.Second, func() {
		mu.Lock()
		order = append(order, 1)
		mu.Unlock()
	})
	clock.AfterFunc(2*time.Second, func() {
		mu.Lock()
		order = append(order, 2)
		mu.Unlock()
	})
	clock.AfterFunc(time.Second, func() {
		mu.Lock()
		order = append(order, 3)
		mu.Unlock()
	})

	clock.Advance(time.Second)
	mu.Lock()
	got := append([]int(nil), order...)
	mu.Unlock()
	if !reflect.DeepEqual(got, []int{1, 3}) {
		t.Fatalf("same-deadline order = %v, want [1 3]", got)
	}

	clock.Advance(time.Second)
	mu.Lock()
	got = append([]int(nil), order...)
	mu.Unlock()
	if !reflect.DeepEqual(got, []int{1, 3, 2}) {
		t.Fatalf("order = %v, want [1 3 2]", got)
	}
	if clock.PendingCount() != 0 {
		t.Fatalf("pending timers = %d, want 0", clock.PendingCount())
	}
}

func TestExponentialBackoffCapAndForget(t *testing.T) {
	backoff := NewExponentialBackoff[string](10*time.Millisecond, 100*time.Millisecond, 2)
	want := []time.Duration{
		10 * time.Millisecond,
		20 * time.Millisecond,
		40 * time.Millisecond,
		80 * time.Millisecond,
		100 * time.Millisecond,
		100 * time.Millisecond,
	}

	for i, expected := range want {
		if got := backoff.When("resource"); got != expected {
			t.Fatalf("call %d delay = %v, want %v", i+1, got, expected)
		}
	}
	if got := backoff.FailureCount("resource"); got != 6 {
		t.Fatalf("failure count = %d, want 6", got)
	}

	backoff.Forget("resource")
	if got := backoff.FailureCount("resource"); got != 0 {
		t.Fatalf("after Forget failure count = %d, want 0", got)
	}
	if got := backoff.When("resource"); got != 10*time.Millisecond {
		t.Fatalf("delay after Forget = %v, want 10ms", got)
	}
}

func TestTokenBucketUsesInjectedClock(t *testing.T) {
	clock := NewVirtualClock(time.Unix(0, 0))
	bucket := NewTokenBucket(clock, 1, 1)

	if delay := bucket.ReserveDelay(); delay != 0 {
		t.Fatalf("first token delay = %v, want 0", delay)
	}
	clock.Advance(time.Second)
	if delay := bucket.ReserveDelay(); delay != 0 {
		t.Fatalf("refilled token delay = %v, want 0", delay)
	}
	if delay := bucket.ReserveDelay(); delay != time.Second {
		t.Fatalf("empty bucket delay = %v, want 1s", delay)
	}

	burstClock := NewVirtualClock(time.Unix(100, 0))
	burstBucket := NewTokenBucket(burstClock, 1, 3)
	for i := 0; i < 3; i++ {
		if delay := burstBucket.ReserveDelay(); delay != 0 {
			t.Fatalf("burst reservation %d delay = %v, want 0", i+1, delay)
		}
	}
	if delay := burstBucket.ReserveDelay(); delay != time.Second {
		t.Fatalf("over-burst delay = %v, want 1s", delay)
	}
}

func TestCombinedRateLimiterTakesMaximum(t *testing.T) {
	clock := NewVirtualClock(time.Unix(2000, 0))
	backoff := NewExponentialBackoff[string](10*time.Millisecond, 100*time.Millisecond, 2)
	bucket := NewTokenBucket(clock, 1, 1)
	limiter := NewCombinedRateLimiter[string](backoff, bucket)

	if delay := limiter.When("key"); delay != 10*time.Millisecond {
		t.Fatalf("first combined delay = %v, want 10ms", delay)
	}

	clock.Advance(10 * time.Millisecond)
	if delay := limiter.When("key"); delay < 990*time.Millisecond {
		t.Fatalf("second combined delay = %v, want at least 990ms", delay)
	}
	limiter.Forget("key")
	if backoff.FailureCount("key") != 0 {
		t.Fatal("Forget did not reset per-key backoff")
	}
}
