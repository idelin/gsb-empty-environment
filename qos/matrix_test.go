package qos

import "testing"

// TestSrTCMMatrix drives every mode against the discrete reference model over
// long randomized event streams, covering all incoming colors and bucket edge
// sizes (size 1, CBS boundary, PBS-class oversize, and large oversize).
func TestSrTCMMatrix(t *testing.T) {
	modes := []Mode{ColorBlind, ColorAware}
	seeds := []uint64{1, 42, 99, 7_777, 123_456_789}

	for _, mode := range modes {
		for _, seed := range seeds {
			cir, cbs, ebs := int64(1_000), int64(100), int64(150)
			events := buildEvents(seed, 5_000)

			sut, err := NewSrTCM(mode, cir, cbs, ebs)
			if err != nil {
				t.Fatalf("seed %d: constructor: %v", seed, err)
			}
			ref := &refSr{cir: cir, cbs: cbs, ebs: ebs}

			for i, ev := range events {
				got := sut.Mark(ev.now, ev.size, ev.incoming)
				want := ref.mark(ev.now, ev.size, ev.incoming, mode)
				if got != want {
					t.Fatalf("srTCM mode=%v seed=%d event=%d now=%d size=%d in=%s: got %s want %s",
						mode, seed, i, ev.now, ev.size, ev.incoming, got, want)
				}
				if gotTc, wantTc := sut.Tc(ev.now), ref.tc; gotTc != wantTc {
					t.Fatalf("srTCM Tc mode=%v seed=%d event=%d: got %d want %d",
						mode, seed, i, gotTc, wantTc)
				}
				if gotTe, wantTe := sut.Te(ev.now), ref.te; gotTe != wantTe {
					t.Fatalf("srTCM Te mode=%v seed=%d event=%d: got %d want %s/%d",
						mode, seed, i, gotTe, want, wantTe)
				}
			}
		}
	}
}

// TestTrTCMMatrix repeats the full-matrix cross-check for the RFC 2698
// marker, including the Tp-first Red ordering and double-bucket Green debit.
func TestTrTCMMatrix(t *testing.T) {
	modes := []Mode{ColorBlind, ColorAware}
	seeds := []uint64{7, 424_242, 3_141_592, 88_888, 2_718_281}

	for _, mode := range modes {
		for _, seed := range seeds {
			cir, pir, cbs, pbs := int64(800), int64(2_000), int64(120), int64(200)
			events := buildEvents(seed, 5_000)

			sut, err := NewTrTCM(mode, cir, pir, cbs, pbs)
			if err != nil {
				t.Fatalf("seed %d: constructor: %v", seed, err)
			}
			ref := &refTr{cir: cir, pir: pir, cbs: cbs, pbs: pbs}

			for i, ev := range events {
				got := sut.Mark(ev.now, ev.size, ev.incoming)
				want := ref.mark(ev.now, ev.size, ev.incoming, mode)
				if got != want {
					t.Fatalf("trTCM mode=%v seed=%d event=%d now=%d size=%d in=%s: got %s want %s",
						mode, seed, i, ev.now, ev.size, ev.incoming, got, want)
				}
				if gotTc, wantTc := sut.Tc(ev.now), ref.tc; gotTc != wantTc {
					t.Fatalf("trTCM Tc mode=%v seed=%d event=%d: got %d want %d",
						mode, seed, i, gotTc, wantTc)
				}
				if gotTp, wantTp := sut.Tp(ev.now), ref.tp; gotTp != wantTp {
					t.Fatalf("trTCM Tp mode=%v seed=%d event=%d: got %d want %d",
						mode, seed, i, gotTp, wantTp)
				}
			}
		}
	}
}

// TestGCRAMatrix cross-checks the GCRA against the textbook reference over
// randomized times and variable costs, and asserts Peek never mutates TAT.
func TestGCRAMatrix(t *testing.T) {
	seeds := []uint64{11, 22, 333, 4_444, 55_555}
	for _, seed := range seeds {
		rng := stepRNG{state: seed}
		interval, tau := int64(100), int64(500)

		sut, err := NewGCRA(interval, tau)
		if err != nil {
			t.Fatalf("seed %d: constructor: %v", seed, err)
		}
		ref := &refGCRA{t: interval, tau: tau}

		now := int64(0)
		for i := 0; i < 5_000; i++ {
			now += rng.between(1, 400)
			cost := rng.between(1, 8)

			tatBefore := sut.TAT()
			peek := sut.Peek(now, cost)
			if sut.TAT() != tatBefore {
				t.Fatalf("seed %d event %d: Peek mutated TAT", seed, i)
			}
			wantAllowed := ref.allow(now, cost)

			d := sut.Allow(now, cost)
			if d.Allowed != wantAllowed {
				t.Fatalf("GCRA seed=%d event=%d now=%d cost=%d: got allowed=%v want %v",
					seed, i, now, cost, d.Allowed, wantAllowed)
			}
			if d.Allowed && sut.TAT() != ref.tat {
				t.Fatalf("GCRA seed=%d event=%d: TAT got %d want %d",
					seed, i, sut.TAT(), ref.tat)
			}
			if peek.Allowed != d.Allowed {
				t.Fatalf("GCRA seed=%d event=%d: Peek %v != Allow %v",
					seed, i, peek.Allowed, d.Allowed)
			}
			if d.Allowed && d.RetryAfter != 0 {
				t.Fatalf("GCRA seed=%d event=%d: allowed but RetryAfter=%d",
					seed, i, d.RetryAfter)
			}
			if !d.Allowed && d.NextAllowed <= now {
				t.Fatalf("GCRA seed=%d event=%d: denied but NextAllowed=%d <= now=%d",
					seed, i, d.NextAllowed, now)
			}
			if d.Remaining < 0 {
				t.Fatalf("GCRA seed=%d event=%d: negative remaining %d",
					seed, i, d.Remaining)
			}
		}
	}
}
