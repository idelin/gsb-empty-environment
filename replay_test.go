package wgverify_test

import (
	"errors"
	"math/rand"
	"testing"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

func TestTAI64NStrictMonotonicTracker(t *testing.T) {
	tracker := wgverify.NewTimestampTracker()
	base := wgverify.TAI64N{Seconds: 0x4000000000000000 + 1000, Nanoseconds: 100}

	mustAccept := func(peer string, ts wgverify.TAI64N) {
		t.Helper()
		if err := tracker.Check(peer, ts); err != nil {
			t.Fatalf("peer=%s ts=%s unexpected rejection: %v", peer, ts, err)
		}
	}
	mustRejectReplay := func(peer string, ts wgverify.TAI64N) {
		t.Helper()
		err := tracker.Check(peer, ts)
		if !errors.Is(err, wgverify.ErrTimestampReplay) {
			t.Fatalf("peer=%s ts=%s err=%v want ErrTimestampReplay", peer, ts, err)
		}
	}

	mustAccept("peer-a", base)
	mustAccept("peer-a", wgverify.TAI64N{Seconds: base.Seconds, Nanoseconds: base.Nanoseconds + 1}) // higher nanos OK
	mustAccept("peer-a", wgverify.TAI64N{Seconds: base.Seconds + 1, Nanoseconds: 0})                // second advance OK

	// Equal timestamp is a replay.
	mustRejectReplay("peer-a", wgverify.TAI64N{Seconds: base.Seconds + 1, Nanoseconds: 0})
	// Regressed seconds rejected.
	mustRejectReplay("peer-a", base)
	// Same second, lower nanos rejected.
	mustRejectReplay("peer-a", wgverify.TAI64N{Seconds: base.Seconds + 1, Nanoseconds: 0})

	// Different peers have independent monotonic cursors.
	mustAccept("peer-b", base)
	mustAccept("peer-b", wgverify.TAI64N{Seconds: base.Seconds + 5, Nanoseconds: 9})

	// A rejected timestamp must not advance the cursor.
	if last, ok := tracker.Last("peer-a"); !ok || last.Seconds != base.Seconds+1 {
		t.Fatalf("peer-a last = %+v ok=%v", last, ok)
	}

	tracker.Reset("peer-a")
	mustAccept("peer-a", base) // after rekey/reset the old timestamp is acceptable again
}

func TestCounterWindowOrderedDuplicatesAndReorder(t *testing.T) {
	w := wgverify.NewCounterWindow()
	for c := uint64(0); c < 10; c++ {
		if err := w.Check(c); err != nil {
			t.Fatalf("ordered counter %d rejected: %v", c, err)
		}
	}
	if err := w.Check(5); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("duplicate 5 err=%v want ErrCounterReplay", err)
	}
	if err := w.Check(0); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("duplicate 0 err=%v", err)
	}
	if w.Last() != 9 {
		t.Fatalf("last = %d want 9", w.Last())
	}

	// Out-of-order delivery inside the window is accepted.
	w2 := wgverify.NewCounterWindow()
	if err := w2.Check(100); err != nil {
		t.Fatal(err)
	}
	freshOutOfOrder := []uint64{99, 98, 97, 96}
	for _, c := range freshOutOfOrder {
		if err := w2.Check(c); err != nil {
			t.Fatalf("out-of-order counter %d rejected: %v", c, err)
		}
	}
	if err := w2.Check(99); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("duplicate reordered 99 err=%v want ErrCounterReplay", err)
	}

	// Exactly at the window boundary (distance 2048) is rejected.
	w3 := wgverify.NewCounterWindow()
	if err := w3.Check(10000); err != nil {
		t.Fatal(err)
	}
	if err := w3.Check(10000 - 2048); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("counter exactly 2048 behind err=%v", err)
	}
	// Distance 2047 is inside the window and fresh -> accepted.
	if err := w3.Check(10000 - 2047); err != nil {
		t.Fatalf("counter 2047 behind rejected: %v", err)
	}
	// Now the boundary counter at distance 2047 is a duplicate.
	if err := w3.Check(10000 - 2047); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatal("duplicate within window not detected")
	}

	// A large forward jump resets the window; ancient counters are rejected.
	w4 := wgverify.NewCounterWindow()
	if err := w4.Check(0); err != nil {
		t.Fatal(err)
	}
	if err := w4.Check(5000); err != nil {
		t.Fatal(err)
	}
	if err := w4.Check(1); !errors.Is(err, wgverify.ErrCounterReplay) {
		t.Fatalf("old counter after jump err=%v", err)
	}
	if err := w4.Check(4999); err != nil {
		t.Fatalf("counter just below jump target should be in new window: %v", err)
	}
}

// counterOracle is a minimal independent model of the RFC 6479 window used to
// property-test the bitmap implementation over randomized sequences.
type counterOracle struct {
	last uint64
	seen map[uint64]bool
}

func newCounterOracle() *counterOracle {
	return &counterOracle{seen: make(map[uint64]bool)}
}

func (o *counterOracle) check(c uint64) bool {
	if c > o.last {
		shift := c - o.last
		if shift >= wgverify.ReplayWindowBits {
			o.seen = make(map[uint64]bool)
		}
		o.last = c
		o.seen[c] = true
		bound := uint64(0)
		if c >= wgverify.ReplayWindowBits-1 {
			bound = c - (wgverify.ReplayWindowBits - 1)
		}
		for k := range o.seen {
			if k < bound {
				delete(o.seen, k)
			}
		}
		return true
	}
	distance := o.last - c
	if distance >= wgverify.ReplayWindowBits {
		return false
	}
	if o.seen[c] {
		return false
	}
	o.seen[c] = true
	return true
}

func TestCounterWindowRandomizedOracle(t *testing.T) {
	rng := rand.New(rand.NewSource(20261202))
	for iteration := 0; iteration < 60; iteration++ {
		window := wgverify.NewCounterWindow()
		oracle := newCounterOracle()
		// Start from a random high base to exercise uint64 arithmetic.
		base := uint64(rng.Int63n(1_000_000))
		if err := window.Check(base); err != nil {
			t.Fatal(err)
		}
		oracle.last = base
		oracle.seen[base] = true

		for step := 0; step < 4000; step++ {
			var c uint64
			switch rng.Intn(5) {
			case 0, 1: // monotonic advance by a small delta
				oracle.last += uint64(rng.Intn(20)) + 1
				c = oracle.last
			case 2: // reorder a recent counter
				if oracle.last > 0 {
					c = oracle.last - uint64(rng.Intn(300))
				} else {
					c = oracle.last
				}
			case 3: // duplicate a recently seen counter
				c = oracle.last - uint64(rng.Intn(50))
			default: // occasional large jump
				oracle.last += uint64(rng.Intn(5000)) + 2048
				c = oracle.last
			}
			wantAccept := oracle.check(c)
			err := window.Check(c)
			gotAccept := err == nil
			if gotAccept != wantAccept {
				t.Fatalf("iter=%d step=%d counter=%d windowAccept=%v oracleAccept=%v err=%v",
					iteration, step, c, gotAccept, wantAccept, err)
			}
			if !gotAccept && !errors.Is(err, wgverify.ErrCounterReplay) {
				t.Fatalf("unexpected error type: %v", err)
			}
		}
	}
}

func TestTransportSessionHardLimits(t *testing.T) {
	start := testTime()

	t.Run("counter cutoff", func(t *testing.T) {
		session := wgverify.NewTransportSession(start)
		// RejectAfterMessages - 1 is still admissible (window jumps/reset).
		if err := session.Check(wgverify.RejectAfterMessages-1, start.Add(time.Second)); err != nil {
			t.Fatalf("counter below cutoff rejected: %v", err)
		}
		for _, c := range []uint64{wgverify.RejectAfterMessages, wgverify.RejectAfterMessages + 1, ^uint64(0)} {
			err := session.Check(c, start.Add(2*time.Second))
			if !errors.Is(err, wgverify.ErrCounterLimit) {
				t.Fatalf("counter=%d err=%v want ErrCounterLimit", c, err)
			}
		}
	})

	t.Run("time cutoff 180s", func(t *testing.T) {
		session := wgverify.NewTransportSession(start)
		if err := session.Check(0, start.Add(179*time.Second)); err != nil {
			t.Fatalf("at 179s: %v", err)
		}
		if err := session.Check(1, start.Add(180*time.Second)); !errors.Is(err, wgverify.ErrSessionExpired) {
			t.Fatalf("at 180s err=%v want ErrSessionExpired", err)
		}
		if err := session.Check(2, start.Add(10*time.Minute)); !errors.Is(err, wgverify.ErrSessionExpired) {
			t.Fatalf("at 600s err=%v want ErrSessionExpired", err)
		}
	})

	t.Run("replay inside session", func(t *testing.T) {
		session := wgverify.NewTransportSession(start)
		now := start.Add(10 * time.Second)
		if err := session.Check(7, now); err != nil {
			t.Fatal(err)
		}
		if err := session.Check(7, now); !errors.Is(err, wgverify.ErrCounterReplay) {
			t.Fatalf("duplicate err=%v", err)
		}
		if err := session.Check(8, now); err != nil {
			t.Fatalf("next counter: %v", err)
		}
	})

	t.Run("CheckTransportFrame integration", func(t *testing.T) {
		session := wgverify.NewTransportSession(start)
		frame := transportFrame(0x01, 0, alignedPayload(16))
		tr, err := wgverify.CheckTransportFrame(frame, session, start.Add(time.Second))
		if err != nil {
			t.Fatal(err)
		}
		if tr.Counter() != 0 {
			t.Fatal("counter mismatch")
		}
		// Replay the same raw frame.
		if _, err := wgverify.CheckTransportFrame(frame, session, start.Add(2*time.Second)); !errors.Is(err, wgverify.ErrCounterReplay) {
			t.Fatalf("replayed frame err=%v", err)
		}
		// A handshake frame is rejected by the transport entry point.
		handshake := sealedInitiation(t, testStaticPub(), taiAt(start, 0), nil)
		if _, err := wgverify.CheckTransportFrame(handshake, session, start.Add(3*time.Second)); !errors.Is(err, wgverify.ErrUnknownFrameType) {
			t.Fatalf("handshake into transport check err=%v", err)
		}
	})
}
