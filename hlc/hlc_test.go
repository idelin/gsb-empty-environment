package hlc

import (
	"errors"
	"sync"
	"testing"
	"time"
)

const testOffset = 100 * time.Millisecond

func newTestClock(t *testing.T, start time.Time) (*Clock, *sync.Mutex) {
	t.Helper()
	var mu sync.Mutex
	now := start
	return NewClock(testOffset, WithWallClock(func() time.Time {
		mu.Lock()
		defer mu.Unlock()
		return now
	})), &mu
}

func TestNowMonotonicAndLogicalTicks(t *testing.T) {
	clock, _ := newTestClock(t, time.Unix(0, 1000))

	first := clock.Now()
	if first.WallTime != 1000 || first.Logical != 0 {
		t.Fatalf("unexpected first timestamp %s", first)
	}
	second := clock.Now()
	if second.WallTime != 1000 || second.Logical != 1 {
		t.Fatalf("frozen wall time should tick logical counter, got %s", second)
	}

	clock.wall = func() time.Time { return time.Unix(0, 2000) }
	third := clock.Now()
	if third.WallTime != 2000 || third.Logical != 0 {
		t.Fatalf("physical advance should reset logical counter, got %s", third)
	}
}

func TestObserveReceiveRule(t *testing.T) {
	clock, _ := newTestClock(t, time.Unix(0, 1000))

	// Local history at wall 1000 with logical 5.
	clock.Now()
	for i := 0; i < 4; i++ {
		clock.Now()
	}
	if got := clock.Peek(); got.Logical != 4 || got.WallTime != 1000 {
		t.Fatalf("unexpected local state %s", got)
	}

	// Remote event on the same wall time merges the logical counters.
	merged, err := clock.Observe(Timestamp{WallTime: 1000, Logical: 2})
	if err != nil {
		t.Fatalf("observe within offset: %v", err)
	}
	if merged.WallTime != 1000 || merged.Logical != 5 {
		t.Fatalf("same-wall merge want (1000,5), got %s", merged)
	}

	// Remote event moderately ahead pulls the wall time forward.
	advanced, err := clock.Observe(Timestamp{WallTime: 1050, Logical: 7})
	if err != nil {
		t.Fatalf("observe ahead within offset: %v", err)
	}
	if advanced.WallTime != 1050 || advanced.Logical != 8 {
		t.Fatalf("ahead merge want (1050,8), got %s", advanced)
	}

	// Remote event behind the local clock keeps the local wall time and
	// ticks the local logical counter.
	behind, err := clock.Observe(Timestamp{WallTime: 1010, Logical: 1})
	if err != nil {
		t.Fatalf("observe behind: %v", err)
	}
	if behind.WallTime != 1050 || behind.Logical != 9 {
		t.Fatalf("behind merge want (1050,9), got %s", behind)
	}
}

func TestObserveRejectsBeyondMaxOffset(t *testing.T) {
	start := time.Unix(0, 1000)
	clock, _ := newTestClock(t, start)
	before := clock.Now()

	// Exactly at the boundary is acceptable.
	boundary := Timestamp{WallTime: start.UnixNano() + int64(testOffset), Logical: 0}
	if _, err := clock.Observe(boundary); err != nil {
		t.Fatalf("timestamp exactly at maxOffset must be accepted: %v", err)
	}

	// One nanosecond past the boundary must be rejected.
	rogue := Timestamp{WallTime: boundary.WallTime + 1, Logical: 42}
	_, err := clock.Observe(rogue)
	if !errors.Is(err, ErrClockOffsetExceeded) {
		t.Fatalf("want ErrClockOffsetExceeded, got %v", err)
	}

	// Rejection must not pollute clock state: local time keeps advancing
	// from the last accepted timestamp.
	after := clock.Now()
	if !after.After(before) || after.WallTime != boundary.WallTime {
		t.Fatalf("clock state polluted by rejected timestamp: before=%s after=%s", before, after)
	}
}
