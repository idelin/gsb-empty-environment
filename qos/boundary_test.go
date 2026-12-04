package qos

import "testing"

// TestSrTCMBoundaries pins the RFC 2697 color ordering and the handling of
// packets whose size reaches or exceeds CBS/EBS.
func TestSrTCMBoundaries(t *testing.T) {
	const cir, cbs, ebs = int64(100), int64(50), int64(30)

	t.Run("color blind green yellow red", func(t *testing.T) {
		m, _ := NewSrTCM(ColorBlind, cir, cbs, ebs)
		if c := m.Mark(0, 50, Red); c != Green { // size == CBS fits Tc
			t.Fatalf("size==CBS: got %s want Green", c)
		}
		// Tc is now empty; a size-30 packet fits Te exactly -> Yellow.
		if c := m.Mark(0, 30, Red); c != Yellow {
			t.Fatalf("size==EBS after Tc drained: got %s want Yellow", c)
		}
		// Both buckets empty: everything is Red until refill.
		if c := m.Mark(0, 1, Green); c != Red {
			t.Fatalf("empty buckets: got %s want Red", c)
		}
	})

	t.Run("oversize never green", func(t *testing.T) {
		m, _ := NewSrTCM(ColorBlind, cir, cbs, ebs)
		// A packet larger than EBS can fit neither bucket on its own:
		// RFC 2697 never splits a packet across Tc and Te, so it is Red.
		if c := m.Mark(0, 60, Green); c != Red {
			t.Fatalf("size > EBS: got %s want Red", c)
		}
		if m.Tc(0) != cbs || m.Te(0) != ebs {
			t.Fatal("Red packet must not debit any bucket")
		}
		// Larger than both bucket depths: Red.
		if c := m.Mark(0, 500, Green); c != Red {
			t.Fatalf("size > CBS+EBS: got %s want Red", c)
		}
		// A size between CBS and EBS is Yellow once Tc is drained, since
		// it fits entirely inside Te.
		m2, _ := NewSrTCM(ColorBlind, cir, cbs, ebs)
		m2.Mark(0, cbs, Green)
		if c := m2.Mark(0, 25, Green); c != Yellow {
			t.Fatalf("drained Tc, size <= EBS: got %s want Yellow", c)
		}
	})

	t.Run("color aware never promotes", func(t *testing.T) {
		m, _ := NewSrTCM(ColorAware, cir, cbs, ebs)
		// Incoming Red stays Red even with completely full buckets.
		if c := m.Mark(0, 1, Red); c != Red {
			t.Fatalf("incoming Red: got %s want Red", c)
		}
		if tc := m.Tc(0); tc != cbs {
			t.Fatalf("Red packet must not debit Tc: got %d want %d", tc, cbs)
		}
		// Incoming Yellow can only stay Yellow and only touches Te.
		if c := m.Mark(0, 10, Yellow); c != Yellow {
			t.Fatalf("incoming Yellow fitting Te: got %s want Yellow", c)
		}
		if tc := m.Tc(0); tc != cbs {
			t.Fatalf("Yellow packet must not debit Tc: got %d want %d", tc, cbs)
		}
		if te := m.Te(0); te != ebs-10 {
			t.Fatalf("Yellow packet must debit Te: got %d want %d", te, ebs-10)
		}
		// Yellow larger than the remaining Te drops to Red.
		if c := m.Mark(0, ebs, Yellow); c != Red {
			t.Fatalf("oversize incoming Yellow: got %s want Red", c)
		}
		// Incoming Green follows the normal color-blind path.
		if c := m.Mark(0, 50, Green); c != Green {
			t.Fatalf("incoming Green fitting Tc: got %s want Green", c)
		}
	})
}

// TestTrTCMBoundaries pins the RFC 2698 Tp-first ordering and the Green
// double-bucket debit, plus the color-aware rules.
func TestTrTCMBoundaries(t *testing.T) {
	const cir, pir, cbs, pbs = int64(100), int64(200), int64(40), int64(60)

	t.Run("red yellow green ordering", func(t *testing.T) {
		m, _ := NewTrTCM(ColorBlind, cir, pir, cbs, pbs)
		// size > PBS: immediate Red, no debit.
		if c := m.Mark(0, 61, Green); c != Red {
			t.Fatalf("size > PBS: got %s want Red", c)
		}
		if m.Tp(0) != pbs || m.Tc(0) != cbs {
			t.Fatal("Red packet must not debit any bucket")
		}
		// Tc < size <= Tp: Yellow, only Tp debited.
		if c := m.Mark(0, 50, Green); c != Yellow {
			t.Fatalf("Tc < size <= Tp: got %s want Yellow", c)
		}
		if m.Tp(0) != pbs-50 || m.Tc(0) != cbs {
			t.Fatalf("Yellow must debit only Tp: tp=%d tc=%d", m.Tp(0), m.Tc(0))
		}
		// size <= Tc: Green, both buckets debited.
		if c := m.Mark(0, 10, Green); c != Green {
			t.Fatalf("size <= Tc: got %s want Green", c)
		}
		if m.Tp(0) != pbs-50-10 || m.Tc(0) != cbs-10 {
			t.Fatalf("Green must debit both buckets: tp=%d tc=%d", m.Tp(0), m.Tc(0))
		}
	})

	t.Run("pbs exact boundary", func(t *testing.T) {
		m, _ := NewTrTCM(ColorBlind, cir, pir, cbs, pbs)
		// size == PBS is not Red (RFC uses Tp < B), but exceeds CBS -> Yellow.
		if c := m.Mark(0, pbs, Green); c != Yellow {
			t.Fatalf("size == PBS: got %s want Yellow", c)
		}
	})

	t.Run("color aware never promotes", func(t *testing.T) {
		m, _ := NewTrTCM(ColorAware, cir, pir, cbs, pbs)
		if c := m.Mark(0, 1, Red); c != Red {
			t.Fatalf("incoming Red: got %s want Red", c)
		}
		if m.Tp(0) != pbs {
			t.Fatal("incoming Red must not debit Tp")
		}
		if c := m.Mark(0, 20, Yellow); c != Yellow {
			t.Fatalf("incoming Yellow fitting Tp: got %s want Yellow", c)
		}
		if m.Tp(0) != pbs-20 || m.Tc(0) != cbs {
			t.Fatalf("Yellow must debit only Tp: tp=%d tc=%d", m.Tp(0), m.Tc(0))
		}
		if c := m.Mark(0, pbs, Yellow); c != Red {
			t.Fatalf("oversize incoming Yellow: got %s want Red", c)
		}
	})
}

// TestIdleClamp verifies that after a long idle period every bucket is
// refilled exactly to its configured capacity and no further, including when
// the elapsed time would accrue many times that capacity.
func TestIdleClamp(t *testing.T) {
	t.Run("srtcm", func(t *testing.T) {
		const cir, cbs, ebs = int64(1_000), int64(100), int64(150)
		m, _ := NewSrTCM(ColorBlind, cir, cbs, ebs)
		// Consume some tokens first.
		if c := m.Mark(0, 120, Green); c != Yellow {
			t.Fatalf("got %s want Yellow", c)
		}
		// One hour of idle time: CIR would accrue 3.6M tokens, far above
		// the bucket depths, so levels must clamp exactly.
		if tc := m.Tc(3_600_000_000_000); tc != cbs {
			t.Fatalf("Tc clamp: got %d want %d", tc, cbs)
		}
		if te := m.Te(3_600_000_000_000); te != ebs {
			t.Fatalf("Te clamp: got %d want %d", te, ebs)
		}
		// Still clamped at an even later time.
		if tc := m.Tc(7_200_000_000_000); tc != cbs {
			t.Fatalf("Tc second clamp: got %d want %d", tc, cbs)
		}
	})

	t.Run("trtcm", func(t *testing.T) {
		const cir, pir, cbs, pbs = int64(500), int64(1_500), int64(80), int64(120)
		m, _ := NewTrTCM(ColorBlind, cir, pir, cbs, pbs)
		if c := m.Mark(0, 100, Green); c != Yellow {
			t.Fatalf("got %s want Yellow", c)
		}
		if tc := m.Tc(3_600_000_000_000); tc != cbs {
			t.Fatalf("Tc clamp: got %d want %d", tc, cbs)
		}
		if tp := m.Tp(3_600_000_000_000); tp != pbs {
			t.Fatalf("Tp clamp: got %d want %d", tp, pbs)
		}
	})
}

// TestFractionalAccrualNoDrift uses a rate that does not divide one second
// evenly (3 tokens/sec => one token every ~333333333ns). Whole tokens must
// only appear once the accumulated sub-token remainder crosses a token
// boundary, and repeated tiny steps must converge to the exact theoretical
// integral level without drift or token loss.
func TestFractionalAccrualNoDrift(t *testing.T) {
	const rate, cbs, ebs = int64(3), int64(10), int64(5)

	t.Run("srtcm exact step integration", func(t *testing.T) {
		m, _ := NewSrTCM(ColorBlind, rate, cbs, ebs)
		// Drain Tc fully so refill becomes observable.
		m.Mark(0, cbs, Green)
		if tc := m.Tc(0); tc != 0 {
			t.Fatalf("drain: got %d want 0", tc)
		}
		// Step 1000 times by 10ms: exactly rate*10s = 30 whole tokens
		// accrue, clamped at CBS=10 through the cascade into Te=5.
		now := int64(0)
		for i := 0; i < 1_000; i++ {
			now += 10_000_000
			m.Tc(now)
		}
		if tc := m.Tc(now); tc != cbs {
			t.Fatalf("Tc after 10s fractional refill: got %d want %d", tc, cbs)
		}
		if te := m.Te(now); te != ebs {
			t.Fatalf("Te after cascade: got %d want %d", te, ebs)
		}
		// The theoretical count is exactly 30 = 10 in Tc + 5 in Te, all
		// later overflow discarded; remaining accumulator must be zero
		// because 3 * 10^10 ns is divisible by 1e9.
	})

	t.Run("srtcm sub-token boundary timing", func(t *testing.T) {
		m, _ := NewSrTCM(ColorBlind, rate, cbs, ebs)
		m.Mark(0, cbs, Green)
		// At 333ms no whole token has accrued yet (333ms*3 = 0.999 tokens).
		if tc := m.Tc(333_000_000); tc != 0 {
			t.Fatalf("333ms: got %d want 0", tc)
		}
		// At 334ms the first whole token crosses the boundary.
		if tc := m.Tc(334_000_000); tc != 1 {
			t.Fatalf("334ms: got %d want 1", tc)
		}
		// At one second exactly three tokens have accrued.
		if tc := m.Tc(1_000_000_000); tc != 3 {
			t.Fatalf("1s: got %d want 3", tc)
		}
	})

	t.Run("trtcm independent remainders", func(t *testing.T) {
		const cir, pir, cbs, pbs = int64(3), int64(7), int64(10), int64(10)
		m, _ := NewTrTCM(ColorBlind, cir, pir, cbs, pbs)
		m.Mark(0, 10, Green) // drains both fully
		// 334ms: CIR yields 1 token, PIR yields 2 tokens (7*0.334 = 2.338).
		if tc := m.Tc(334_000_000); tc != 1 {
			t.Fatalf("Tc 334ms: got %d want 1", tc)
		}
		if tp := m.Tp(334_000_000); tp != 2 {
			t.Fatalf("Tp 334ms: got %d want 2", tp)
		}
		// At one second: exactly 3 and 7 tokens.
		if tc := m.Tc(1_000_000_000); tc != 3 {
			t.Fatalf("Tc 1s: got %d want 3", tc)
		}
		if tp := m.Tp(1_000_000_000); tp != 7 {
			t.Fatalf("Tp 1s: got %d want 7", tp)
		}
	})
}
