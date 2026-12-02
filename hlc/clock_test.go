package hlc_test

import (
	"errors"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
)

func TestTimestampStrictTotalOrder(t *testing.T) {
	base := time.Unix(1000, 0)
	a := hlc.Timestamp{WallTime: base.UnixNano(), Logical: 0}
	b := hlc.Timestamp{WallTime: base.UnixNano(), Logical: 1}
	c := hlc.Timestamp{WallTime: base.UnixNano() + 1, Logical: 0}

	if !a.Before(b) || !b.Before(c) || !a.Before(c) {
		t.Fatalf("expected order a < b < c, got compare a/b=%d b/c=%d", a.Compare(b), b.Compare(c))
	}
	if a.Next().Compare(b) != 0 {
		t.Fatalf("Next() must produce the immediate successor")
	}
	// Any timestamp at a larger physical component dominates every logical
	// tick at the smaller physical component.
	largeLogical := hlc.Timestamp{WallTime: base.UnixNano(), Logical: 1 << 30}
	if !c.After(largeLogical) {
		t.Fatalf("physical component must dominate the logical component")
	}
	if !a.Equal(a) || a.Compare(a) != 0 {
		t.Fatalf("identical timestamps must compare equal")
	}
}

func TestLocalAdvanceMonotonic(t *testing.T) {
	manual := hlc.NewManual(time.Unix(100, 0))
	clock := hlc.NewClock(manual.Now, 50*time.Millisecond)

	first := clock.Now()
	second := clock.Now() // physical unchanged: logical must tick.
	if second.WallTime != first.WallTime || second.Logical != first.Logical+1 {
		t.Fatalf("expected logical tick at fixed physical time, got %s -> %s", first, second)
	}

	manual.Advance(10 * time.Millisecond)
	third := clock.Now()
	if third.WallTime <= second.WallTime || third.Logical != 0 {
		t.Fatalf("physical advance must reset logical, got %s after %s", third, second)
	}
}

func TestUpdateMergeRule(t *testing.T) {
	manual := hlc.NewManual(time.Unix(1000, 0))
	maxOffset := 100 * time.Millisecond
	clock := hlc.NewClock(manual.Now, maxOffset)

	local := clock.Now()

	// Remote shares the physical component but carries a larger logical tick.
	remote := hlc.Timestamp{WallTime: local.WallTime, Logical: local.Logical + 5}
	merged, err := clock.Update(remote)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if merged.WallTime != local.WallTime || merged.Logical != remote.Logical+1 {
		t.Fatalf("expected logical max+1 merge, got %s", merged)
	}

	// A remote timestamp in the physical future but within maxOffset wins.
	future := hlc.Timestamp{WallTime: local.WallTime + int64(50*time.Millisecond), Logical: 0}
	merged, err = clock.Update(future)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if merged.WallTime != future.WallTime || merged.Logical != 1 {
		t.Fatalf("expected future physical + logical 1, got %s", merged)
	}
}

func TestUpdateOutOfOrderStillMonotonic(t *testing.T) {
	manual := hlc.NewManual(time.Unix(1000, 0))
	clock := hlc.NewClock(manual.Now, time.Second)

	latest := clock.Now()
	stale := hlc.Timestamp{WallTime: latest.WallTime - int64(10*time.Millisecond), Logical: 100}
	merged, err := clock.Update(stale)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if !merged.After(latest) {
		t.Fatalf("merge of a stale timestamp must still advance the clock: %s <= %s", merged, latest)
	}
}

func TestUpdateRejectsExcessiveSkew(t *testing.T) {
	manual := hlc.NewManual(time.Unix(1000, 0))
	maxOffset := 100 * time.Millisecond
	clock := hlc.NewClock(manual.Now, maxOffset)
	before := clock.Now()

	remote := hlc.Timestamp{WallTime: manual.Now() + int64(maxOffset) + 1, Logical: 0}
	_, err := clock.Update(remote)
	if !errors.Is(err, hlc.ErrMaxOffsetExceeded) {
		t.Fatalf("expected ErrMaxOffsetExceeded, got %v", err)
	}
	if !clock.Last().Equal(before) {
		t.Fatalf("clock state must remain untouched on skew violation: %s != %s", clock.Last(), before)
	}

	// Exactly at the boundary is acceptable.
	boundary := hlc.Timestamp{WallTime: manual.Now() + int64(maxOffset), Logical: 0}
	if _, err := clock.Update(boundary); err != nil {
		t.Fatalf("boundary timestamp must be accepted, got %v", err)
	}
}

func TestConcurrentNowMonotonic(t *testing.T) {
	manual := hlc.NewManual(time.Unix(1000, 0))
	clock := hlc.NewClock(manual.Now, time.Second)

	const goroutines = 32
	const perGoroutine = 200
	var wg sync.WaitGroup
	results := make([][]hlc.Timestamp, goroutines)
	wg.Add(goroutines)
	for i := 0; i < goroutines; i++ {
		go func(idx int) {
			defer wg.Done()
			seen := make([]hlc.Timestamp, perGoroutine)
			for j := range seen {
				seen[j] = clock.Now()
			}
			results[idx] = seen
		}(i)
	}
	wg.Wait()

	all := make(map[hlc.Timestamp]struct{}, goroutines*perGoroutine)
	for _, seen := range results {
		for j := 1; j < len(seen); j++ {
			if !seen[j].After(seen[j-1]) {
				t.Fatalf("per-goroutine timestamps not monotonic: %s -> %s", seen[j-1], seen[j])
			}
		}
		for _, ts := range seen {
			if _, dup := all[ts]; dup {
				t.Fatalf("duplicate timestamp issued: %s", ts)
			}
			all[ts] = struct{}{}
		}
	}
}
