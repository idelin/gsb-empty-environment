package qos

import "testing"

// TestNonMonotonicTime ensures a backwards or repeated clock reading never
// removes tokens or moves state backwards: markers must simply hold state.
func TestNonMonotonicTime(t *testing.T) {
	sr, _ := NewSrTCM(ColorBlind, 1_000, 100, 50)
	sr.Mark(1_000, 40, Green)
	tc, te := sr.Tc(1_000), sr.Te(1_000)
	if tc != 60 || te != 50 {
		t.Fatalf("unexpected initial levels tc=%d te=%d", tc, te)
	}
	// Repeated and older timestamps must leave the levels untouched.
	for _, ts := range []int64{1_000, 999, 0, -100} {
		if got := sr.Tc(ts); got != tc {
			t.Fatalf("Tc moved on stale time %d: got %d want %d", ts, got, tc)
		}
		if got := sr.Te(ts); got != te {
			t.Fatalf("Te moved on stale time %d: got %d want %d", ts, got, te)
		}
	}

	tr, _ := NewTrTCM(ColorBlind, 500, 1_000, 80, 120)
	tr.Mark(2_000, 30, Green)
	tc2, tp2 := tr.Tc(2_000), tr.Tp(2_000)
	if tc2 != 50 || tp2 != 90 {
		t.Fatalf("unexpected initial levels tc=%d tp=%d", tc2, tp2)
	}
	for _, ts := range []int64{2_000, 1_999, 0} {
		if got := tr.Tc(ts); got != tc2 || tr.Tp(ts) != tp2 {
			t.Fatalf("trTCM moved on stale time %d", ts)
		}
	}

	g, _ := NewGCRA(100, 500)
	g.Allow(1_000, 2)
	tat := g.TAT()
	g.Allow(500, 2) // stale reading cannot advance or rewind TAT
	if g.TAT() != tat {
		t.Fatalf("GCRA TAT changed on stale time: %d != %d", g.TAT(), tat)
	}
}

// TestWallClockEntrypoints simply exercises the time.Now-driven wrappers so
// the injected-clock and wall-clock paths stay in sync structurally.
func TestWallClockEntrypoints(t *testing.T) {
	g, err := NewGCRAFromRate(10_000, 8)
	if err != nil {
		t.Fatal(err)
	}
	if d := g.AllowNow(1); !d.Allowed {
		t.Fatalf("AllowNow rejected fresh packet: %+v", d)
	}

	sr, _ := NewSrTCM(ColorAware, 10_000, 100, 50)
	if c := sr.MarkNow(10, Yellow); c != Yellow {
		t.Fatalf("MarkNow: got %s want Yellow", c)
	}

	tr, _ := NewTrTCM(ColorBlind, 5_000, 10_000, 100, 100)
	if c := tr.MarkNow(10, Green); c != Green {
		t.Fatalf("MarkNow: got %s want Green", c)
	}
}

// TestColorString covers the diagnostic rendering and the Marker interface.
func TestColorStringAndInterface(t *testing.T) {
	if Green.String() != "Green" || Yellow.String() != "Yellow" || Red.String() != "Red" {
		t.Fatal("unexpected color rendering")
	}
	var _ Marker = (*SrTCM)(nil)
	var _ Marker = (*TrTCM)(nil)
}
