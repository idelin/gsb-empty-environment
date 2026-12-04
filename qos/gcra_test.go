package qos

import (
	"sync"
	"testing"
)

// TestGCRAInitialBurst verifies the tau = burst*T convention admits exactly
// burst+1 unit packets back to back on an idle meter.
func TestGCRAInitialBurst(t *testing.T) {
	const rate, burst = int64(1_000), int64(5)
	g, err := NewGCRAFromRate(rate, burst)
	if err != nil {
		t.Fatal(err)
	}
	wantT := int64(1_000_000) // 1e9 / 1000
	if g.T() != wantT {
		t.Fatalf("interval: got %d want %d", g.T(), wantT)
	}
	if g.Tau() != burst*wantT {
		t.Fatalf("tau: got %d want %d", g.Tau(), burst*wantT)
	}

	for i := 0; i <= int(burst); i++ {
		d := g.Allow(0, 1)
		if !d.Allowed {
			t.Fatalf("back-to-back packet %d of %d rejected", i, burst)
		}
		if d.RetryAfter != 0 {
			t.Fatalf("packet %d: unexpected RetryAfter %d", i, d.RetryAfter)
		}
	}
	// The (burst+2)-th packet must be rejected until one interval elapses.
	d := g.Allow(0, 1)
	if d.Allowed {
		t.Fatal("expected burst-exhaustion rejection")
	}
	// TAT is now (burst+1)*T; the next unit packet becomes conforming at
	// TAT - tau = T, i.e. one full interval after the burst.
	if d.RetryAfter != wantT {
		t.Fatalf("retry: got %d want %d", d.RetryAfter, wantT)
	}
	if d.NextAllowed != wantT {
		t.Fatalf("next allowed: got %d want %d", d.NextAllowed, wantT)
	}
	// Waiting exactly one interval clears the backlog.
	if d := g.Allow(wantT, 1); !d.Allowed {
		t.Fatalf("packet after one interval rejected: %+v", d)
	}
}

// TestGCRAPeekIsPure confirms repeated Peek calls return identical decisions
// and never advance TAT, while Allow commits exactly once.
func TestGCRAPeekIsPure(t *testing.T) {
	g, _ := NewGCRA(100, 250)
	for i := 0; i < 5; i++ {
		d := g.Peek(0, 3)
		if !d.Allowed {
			t.Fatalf("peek %d: expected allowed on idle meter", i)
		}
	}
	if g.TAT() != 0 {
		t.Fatalf("Peek advanced TAT to %d", g.TAT())
	}

	peek := g.Peek(0, 3)
	commit := g.Allow(0, 3)
	if peek.Allowed != commit.Allowed || peek.NextAllowed != commit.NextAllowed {
		t.Fatalf("Peek/Allow mismatch: %+v vs %+v", peek, commit)
	}
	if g.TAT() != commit.NextAllowed {
		t.Fatalf("TAT not committed: %d != %d", g.TAT(), commit.NextAllowed)
	}
	// A second identical Allow at the same time must now be rejected.
	if d := g.Allow(0, 3); d.Allowed {
		t.Fatal("second Allow at same time must be rejected")
	}
}

// TestGCRAVariableCost exercises multi-token weights, remaining quota
// accounting, and recovery after idle time.
func TestGCRAVariableCost(t *testing.T) {
	g, _ := NewGCRA(10, 40) // T=10, tau=40 -> 5 unit burst

	// A cost-3 packet on an idle meter is conforming and leaves 2 units of
	// headroom (tau=40 minus 3*T=30 -> floor(10/10)=1 immediately...).
	d := g.Allow(0, 3)
	if !d.Allowed {
		t.Fatal("cost-3 idle packet rejected")
	}
	// TAT advanced to 3T=30; with tau=40 the headroom is 40-30=10, i.e.
	// one further unit packet (10/10 + 1 = 2).
	if d.Remaining != 2 {
		t.Fatalf("remaining after cost 3: got %d want 2", d.Remaining)
	}

	// cost-4 no longer fits at t=0 (TAT=30, limit = 30+30 = 60 > 40).
	if d := g.Peek(0, 4); d.Allowed {
		t.Fatal("oversize burst packet unexpectedly allowed")
	}

	// After enough idle time the meter returns to its full allowance.
	full := g.BurstTokens(1_000)
	if full != 5 {
		t.Fatalf("recovered burst tokens: got %d want 5", full)
	}
	if d := g.Allow(1_000, 4); !d.Allowed {
		t.Fatalf("cost-4 after idle rejected: %+v", d)
	}
}

// TestGCRARetryAfter proves the returned wait time is exactly the sleep
// needed to make the same packet conform.
func TestGCRARetryAfter(t *testing.T) {
	g, _ := NewGCRA(25, 100)
	// Fill the schedule with a heavy packet.
	if d := g.Allow(0, 5); !d.Allowed {
		t.Fatal("initial heavy packet rejected")
	}
	d := g.Allow(0, 2)
	if d.Allowed {
		t.Fatal("expected backlog rejection")
	}
	// One nanosecond before the advertised time still rejects.
	if peek := g.Peek(d.NextAllowed-1, 2); peek.Allowed {
		t.Fatal("packet allowed one ns before NextAllowed")
	}
	if peek := g.Peek(d.NextAllowed, 2); !peek.Allowed {
		t.Fatalf("packet still rejected at NextAllowed=%d", d.NextAllowed)
	}
}

// TestGCRAZeroCostAndReset covers the zero-weight fast path and Reset.
func TestGCRAZeroCostAndReset(t *testing.T) {
	g, _ := NewGCRA(10, 30)
	before := g.TAT()
	d := g.Allow(123, 0)
	if !d.Allowed || g.TAT() != before {
		t.Fatalf("zero-cost packet altered state: %+v tat=%d", d, g.TAT())
	}
	g.Allow(0, 4)
	g.Reset(500)
	if g.TAT() != 500 {
		t.Fatalf("reset TAT: got %d want 500", g.TAT())
	}
	if d := g.Allow(500, 4); !d.Allowed {
		t.Fatalf("post-reset burst unavailable: %+v", d)
	}
}

// TestGCRAConcurrent hammers Allow from many goroutines; it mainly serves
// the race detector and asserts no decision reports a negative quota.
func TestGCRAConcurrent(t *testing.T) {
	g, _ := NewGCRA(100, 1_000)
	var wg sync.WaitGroup
	for w := 0; w < 16; w++ {
		wg.Add(1)
		go func(seed int) {
			defer wg.Done()
			now := int64(seed)
			for i := 0; i < 2_000; i++ {
				now += int64((i + seed) % 7)
				d := g.Allow(now, int64(1+(i%5)))
				if d.Remaining < 0 {
					t.Errorf("negative remaining %d", d.Remaining)
					return
				}
			}
		}(w)
	}
	wg.Wait()
}

// TestGCRAConstructorValidation guards parameter validation.
func TestGCRAConstructorValidation(t *testing.T) {
	if _, err := NewGCRA(0, 10); err == nil {
		t.Fatal("zero interval must be rejected")
	}
	if _, err := NewGCRA(10, -1); err == nil {
		t.Fatal("negative tau must be rejected")
	}
	if _, err := NewGCRAFromRate(0, 1); err == nil {
		t.Fatal("zero rate must be rejected")
	}
	if _, err := NewSrTCM(ColorBlind, 1, 0, 1); err == nil {
		t.Fatal("zero CBS must be rejected")
	}
	if _, err := NewTrTCM(ColorBlind, 10, 5, 1, 1); err == nil {
		t.Fatal("PIR < CIR must be rejected")
	}
	if _, err := NewTrTCM(Mode(99), 10, 20, 1, 1); err == nil {
		t.Fatal("invalid mode must be rejected")
	}
}
