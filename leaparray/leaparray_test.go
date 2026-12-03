package leaparray_test

import (
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-465d7679b9/leaparray"
)

func newTestArray(t *testing.T, clock leaparray.Clock, sampleCount int, intervalMs int64) *leaparray.LeapArray {
	t.Helper()
	la, err := leaparray.NewWithClock(sampleCount, intervalMs, clock)
	if err != nil {
		t.Fatalf("NewWithClock: %v", err)
	}
	return la
}

func TestWindowStartAlignmentAndStableIdx(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(1234))
	la := newTestArray(t, clock, 4, 100)

	w := la.CurrentWindow()
	if got := w.WindowStart(); got != 1200 {
		t.Fatalf("windowStart = %d, want 1200", got)
	}
	if got := la.WindowStart(); got != 1200 {
		t.Fatalf("WindowStart() = %d, want 1200", got)
	}

	// Same bucket while inside the interval; same wrap pointer.
	clock.Advance(50 * time.Millisecond)
	if la.CurrentWindow() != w {
		t.Fatal("CurrentWindow changed within the same interval")
	}

	clock.Advance(50 * time.Millisecond)
	w2 := la.CurrentWindow()
	if w2.WindowStart() != 1300 {
		t.Fatalf("windowStart = %d, want 1300", w2.WindowStart())
	}
}

func TestRolloverZeroesStaleCounters(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	la := newTestArray(t, clock, 2, 100)

	first := la.CurrentWindow()
	la.AddPass()
	la.AddSuccess(10)
	la.AddError(20)
	if b := first.Bucket(); b.Pass() != 1 || b.Success() != 1 || b.Error() != 1 {
		t.Fatalf("unexpected bucket counters: %+v", b)
	}

	// Reuse the same slot exactly two intervals later: counters must reset.
	clock.Advance(200 * time.Millisecond)
	reused := la.CurrentWindow()
	if reused != first {
		t.Fatal("ring slot should be reused at idx 0")
	}
	if reused.WindowStart() != 200 {
		t.Fatalf("windowStart = %d, want 200", reused.WindowStart())
	}
	if b := reused.Bucket(); b.Pass() != 0 || b.Success() != 0 || b.Error() != 0 ||
		b.Slow() != 0 || b.RTSumMs() != 0 || b.RTSamples() != 0 {
		t.Fatalf("stale counters leaked into new window: %+v", b)
	}
}

func TestSilentJumpAcrossManyPeriods(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	const samples, interval = 4, int64(100)
	la := newTestArray(t, clock, samples, interval)

	// Populate every slot with old-period data.
	for i := 0; i < samples; i++ {
		la.AddError(1)
		la.AddPass()
		clock.Advance(time.Duration(interval) * time.Millisecond)
	}
	// The oldest window is exactly one span old and has expired; the other
	// three remain live.
	if snap := la.SnapshotNow(); snap.Error != int64(samples-1) || snap.WindowSize != samples-1 {
		t.Fatalf("setup snapshot = %+v, want %d live errors", snap, samples-1)
	}

	// Silence: skip far beyond any live window, then touch one slot.
	clock.Advance(10 * time.Duration(la.SpanMs()) * time.Millisecond)
	fresh := la.CurrentWindow()
	if b := fresh.Bucket(); b.Error() != 0 || b.Pass() != 0 || b.Slow() != 0 {
		t.Fatalf("reused slot carried stale data after silent jump: %+v", b)
	}

	la.AddSuccess(5)
	snap := la.SnapshotNow()
	if snap.Error != 0 || snap.Success != 1 || snap.Pass != 0 {
		t.Fatalf("post-jump snapshot contaminated by history: %+v", snap)
	}

	// Walking the rest of the ring recycles each slot with zeroed counters.
	for i := 0; i < samples; i++ {
		clock.Advance(time.Duration(interval) * time.Millisecond)
		w := la.CurrentWindow()
		if b := w.Bucket(); b.Error() != 0 || b.Pass() != 0 {
			t.Fatalf("slot %d not zeroed on reuse: %+v", i, b)
		}
	}
}

func TestSnapshotExcludesExpiredWindows(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	la := newTestArray(t, clock, 3, 100)

	for i := 0; i < 3; i++ {
		la.AddSuccess(1)
		clock.Advance(100 * time.Millisecond)
	}

	// At t=300 the t=0 window (start 0) is exactly one span old and expires.
	if snap := la.SnapshotNow(); snap.WindowSize != 2 || snap.Completed() != 2 {
		t.Fatalf("snapshot = %+v, want 2 live windows / 2 completed", snap)
	}

	clock.Advance(100 * time.Millisecond)
	// At t=400 only the window starting at 200 remains live.
	if snap := la.SnapshotNow(); snap.WindowSize != 1 || snap.Completed() != 1 {
		t.Fatalf("snapshot = %+v, want 1 live window / 1 completed", snap)
	}

	clock.Advance(300 * time.Millisecond)
	if snap := la.SnapshotNow(); snap.WindowSize != 0 || snap.Completed() != 0 {
		t.Fatalf("snapshot = %+v, want fully empty window", snap)
	}
}

func TestSnapshotAggregationAndRatios(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	la := newTestArray(t, clock, 4, 100)

	// Window 0: 2 success, 2 error, 3 slow.
	la.AddSuccess(10)
	la.AddSuccess(20)
	la.AddError(30)
	la.AddError(40)
	la.AddSlow()
	la.AddSlow()
	la.AddSlow()

	clock.Advance(100 * time.Millisecond)
	// Window 1: 1 success, 1 error, 1 slow.
	la.AddSuccess(50)
	la.AddError(60)
	la.AddSlow()

	snap := la.SnapshotNow()
	if snap.Completed() != 6 || snap.Success != 3 || snap.Error != 3 || snap.Slow != 4 {
		t.Fatalf("aggregated counters wrong: %+v", snap)
	}
	if snap.ErrorRatio() != 0.5 || snap.SlowRatio() != 4.0/6.0 {
		t.Fatalf("ratios wrong: error=%v slow=%v", snap.ErrorRatio(), snap.SlowRatio())
	}
	if snap.RTSumMs != 210 || snap.RTSamples != 6 || snap.MaxRtMs != 60 || snap.MinRtMs != 10 {
		t.Fatalf("RT stats wrong: %+v", snap)
	}

	var empty leaparray.Snapshot
	if empty.ErrorRatio() != 0 || empty.SlowRatio() != 0 || empty.AvgRtMs() != 0 {
		t.Fatal("empty snapshot must report zero ratios")
	}
}

func TestConcurrentFlipRaces(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	const samples, interval = 8, int64(10)
	la := newTestArray(t, clock, samples, interval)

	const goroutines, iterations = 16, 400
	var wg sync.WaitGroup
	wg.Add(goroutines)
	for g := 0; g < goroutines; g++ {
		go func(seed int) {
			defer wg.Done()
			for i := 0; i < iterations; i++ {
				// Deterministically cross bucket boundaries and ring laps.
				clock.Advance(time.Duration((seed+i)%3) * time.Millisecond)
				la.AddPass()
				if i%2 == 0 {
					la.AddSuccess(int64(i % 50))
				} else {
					la.AddError(int64(i % 50))
				}
				if i%7 == 0 {
					la.AddSlow()
				}
				_ = la.SnapshotNow()
				_ = la.Values()
			}
		}(g)
	}
	wg.Wait()

	// Every completed call was recorded exactly once somewhere in the ring.
	var totalCompleted int64
	for _, w := range la.Values() {
		b := w.Bucket()
		totalCompleted += b.Success() + b.Error()
	}
	// Some entries may have aged out of the span, so only assert a sane bound.
	if totalCompleted > int64(goroutines*iterations) {
		t.Fatalf("completed count %d exceeds total calls %d", totalCompleted, goroutines*iterations)
	}

	// No live bucket may carry counters from a window other than its own:
	// re-walk every slot after advancing and assert clean resets.
	clock.Advance(10 * time.Duration(la.SpanMs()) * time.Millisecond)
	for i := 0; i < samples; i++ {
		clock.Advance(time.Duration(interval) * time.Millisecond)
		if b := la.CurrentWindow().Bucket(); b.Pass() != 0 || b.Success() != 0 || b.Error() != 0 {
			t.Fatalf("stale data survived recycling: %+v", b)
		}
	}
}

func TestConcurrentFirstTouchCASConverges(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	la := newTestArray(t, clock, 4, 100)

	const goroutines = 32
	var wg sync.WaitGroup
	wg.Add(goroutines)
	wins := make([]*leaparray.WindowWrap, goroutines)
	for i := range wins {
		go func(idx int) {
			defer wg.Done()
			wins[idx] = la.CurrentWindow()
		}(i)
	}
	wg.Wait()
	for i := 1; i < goroutines; i++ {
		if wins[i] != wins[0] {
			t.Fatal("first-touch CAS installed more than one wrap in a slot")
		}
	}
	if la.CurrentWindow() != wins[0] {
		t.Fatal("installed wrap not stable on subsequent reads")
	}
}

func TestInFlightCounterAndReset(t *testing.T) {
	clock := leaparray.NewFakeClock(time.UnixMilli(0))
	la := newTestArray(t, clock, 2, 100)

	la.IncreaseInFlight()
	la.IncreaseInFlight()
	la.AddSuccess(1)
	if la.CurrentInFlight() != 2 {
		t.Fatalf("inflight = %d, want 2", la.CurrentInFlight())
	}

	// In-flight survives bucket recycling (it is not bucket-bound).
	clock.Advance(200 * time.Millisecond)
	_ = la.CurrentWindow()
	if la.CurrentInFlight() != 2 {
		t.Fatalf("inflight = %d after rollover, want 2", la.CurrentInFlight())
	}

	la.DecreaseInFlight()
	la.DecreaseInFlight()
	if la.CurrentInFlight() != 0 {
		t.Fatalf("inflight = %d, want 0", la.CurrentInFlight())
	}

	la.AddError(1)
	la.Reset()
	if snap := la.SnapshotNow(); snap.Error != 0 || la.CurrentInFlight() != 0 {
		t.Fatalf("Reset did not clear state: %+v", snap)
	}
}

func TestConstructorValidation(t *testing.T) {
	if _, err := leaparray.New(0, 100); err == nil {
		t.Fatal("expected error for sampleCount=0")
	}
	if _, err := leaparray.New(2, 0); err == nil {
		t.Fatal("expected error for intervalMs=0")
	}
	if _, err := leaparray.NewWithClock(2, 100, nil); err == nil {
		t.Fatal("expected error for nil clock")
	}
}
