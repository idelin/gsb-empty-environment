package txmsg

import (
	"context"
	"testing"
	"time"
)

func TestFakeClockFiresInDeadlineOrder(t *testing.T) {
	start := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	clock := NewFakeClock(start)

	late := clock.After(10 * time.Second)
	early := clock.After(2 * time.Second)
	mid := clock.After(5 * time.Second)

	clock.Advance(3 * time.Second)
	select {
	case fired := <-early:
		if !fired.Equal(start.Add(3 * time.Second)) {
			t.Fatalf("early timer fired at %v", fired)
		}
	default:
		t.Fatal("early timer should have fired")
	}
	select {
	case <-mid:
		t.Fatal("mid timer must not fire yet")
	default:
	}

	clock.Advance(8 * time.Second)
	select {
	case <-mid:
	default:
		t.Fatal("mid timer should fire on second advance")
	}
	select {
	case <-late:
	default:
		t.Fatal("late timer should fire on second advance")
	}
	if clock.PendingTimers() != 0 {
		t.Fatalf("no pending timers expected, got %d", clock.PendingTimers())
	}
}

func TestFakeClockSleepAndCancel(t *testing.T) {
	clock := NewFakeClock(time.Now())
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := clock.Sleep(ctx, time.Minute); err == nil {
		t.Fatal("canceled sleep should return context error")
	}

	clock2 := NewFakeClock(time.Now())
	ok := make(chan error, 1)
	go func() { ok <- clock2.Sleep(context.Background(), 5*time.Second) }()
	waitForTimers(t, clock2, 1)
	clock2.Advance(5 * time.Second)
	if err := <-ok; err != nil {
		t.Fatalf("timed sleep should succeed: %v", err)
	}
}

func waitForTimers(t *testing.T, clock *FakeClock, want int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if clock.PendingTimers() >= want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for %d timers, have %d", want, clock.PendingTimers())
}

func TestRealClockSleep(t *testing.T) {
	clock := NewRealClock()
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := clock.Sleep(ctx, time.Hour); err == nil {
		t.Fatal("expected context cancellation error")
	}
	if err := clock.Sleep(context.Background(), time.Millisecond); err != nil {
		t.Fatalf("short sleep: %v", err)
	}
}
