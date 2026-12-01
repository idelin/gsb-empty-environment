package bbrv2

import (
	"testing"

	"prescreen.local/ps-b942e73690/clock"
)

const mss = 1200

func newTestController() (*clock.ManualClock, *Controller) {
	clk := clock.NewManualClock()
	c := New(clk, Config{MaxDatagramSize: mss})
	return clk, c
}

// driveRound completes one delivery round with the given per-packet delivery
// rate sample and no loss or ECN.
func driveRound(t *testing.T, clk *clock.ManualClock, c *Controller, packets int, rate int64, rtt clock.Duration) {
	t.Helper()
	now := clk.Now()
	for i := 0; i < packets; i++ {
		c.OnSent(now, mss)
	}
	clk.Advance(rtt)
	now = clk.Now()
	for i := 0; i < packets; i++ {
		c.OnAcked(now, mss, rate)
		c.ObserveRTT(now, rtt)
	}
}

func TestMinCwndInvariant(t *testing.T) {
	_, c := newTestController()
	floor := 2 * mss
	// Even under sustained heavy loss the window must never fall below 2 MSS.
	for i := 0; i < 100; i++ {
		c.OnSent(c.clock.Now(), mss)
		c.OnLost(c.clock.Now(), mss)
	}
	if c.Cwnd() < floor {
		t.Fatalf("cwnd %d below minimum %d", c.Cwnd(), floor)
	}
}

func TestStartupToDrainOnStall(t *testing.T) {
	clk, c := newTestController()
	// First rounds establish a bandwidth estimate with >25% growth.
	driveRound(t, clk, c, 8, 1_000_000, clock.Milliseconds(50))
	if c.State() != Startup {
		t.Fatalf("should remain in Startup, got %v", c.State())
	}
	driveRound(t, clk, c, 8, 1_500_000, clock.Milliseconds(50))
	// Then stall (no growth) for startupFullRounds rounds.
	for i := 0; i < startupFullRounds; i++ {
		driveRound(t, clk, c, 8, 1_500_000, clock.Milliseconds(50))
	}
	if c.State() != Drain && c.State() != ProbeBW {
		t.Fatalf("expected Drain/ProbeBW after bandwidth stall, got %v", c.State())
	}
	if c.InflightHi() == 0 {
		t.Fatal("inflight_hi must be established when leaving Startup")
	}
}

func TestStartupExitsOnLoss(t *testing.T) {
	clk, c := newTestController()
	// Establish bandwidth first.
	driveRound(t, clk, c, 8, 2_000_000, clock.Milliseconds(40))
	driveRound(t, clk, c, 8, 3_000_000, clock.Milliseconds(40))
	// A round with >=2% loss.
	now := clk.Now()
	for i := 0; i < 100; i++ {
		c.OnSent(now, mss)
	}
	clk.Advance(clock.Milliseconds(40))
	now = clk.Now()
	for i := 0; i < 97; i++ {
		c.OnAcked(now, mss, 3_000_000)
	}
	for i := 0; i < 3; i++ {
		c.OnLost(now, mss)
	}
	c.ObserveRTT(now, clock.Milliseconds(40))
	if c.State() == Startup {
		t.Fatalf("Startup must exit on excessive loss, got %v", c.State())
	}
}

func TestECNShrinksInflightHi(t *testing.T) {
	clk, c := newTestController()
	// Reach ProbeBW first.
	driveRound(t, clk, c, 16, 4_000_000, clock.Milliseconds(40))
	driveRound(t, clk, c, 16, 6_000_000, clock.Milliseconds(40))
	for i := 0; i < startupFullRounds+1; i++ {
		driveRound(t, clk, c, 16, 6_000_000, clock.Milliseconds(40))
	}
	// Drain the queue so the machine enters ProbeBW.
	for c.State() == Drain {
		driveRound(t, clk, c, 4, 6_000_000, clock.Milliseconds(40))
	}
	if c.State() != ProbeBW {
		t.Fatalf("expected ProbeBW, got %v", c.State())
	}
	prevHi := c.InflightHi()
	// ECN marks above alpha (1/2) over the acked population.
	now := clk.Now()
	for i := 0; i < 10; i++ {
		c.OnSent(now, mss)
	}
	for i := 0; i < 10; i++ {
		c.OnAcked(now, mss, 6_000_000)
	}
	c.OnECN(now, 8, 10)
	if c.InflightHi() == 0 || c.InflightHi() >= prevHi {
		t.Fatalf("ECN must shrink inflight_hi: before=%d after=%d", prevHi, c.InflightHi())
	}
	if c.roundLostPkts != 0 {
		t.Fatal("ECN marks must not be counted as losses")
	}
}

func TestProbeRTTEntryAndExit(t *testing.T) {
	clk, c := newTestController()
	driveRound(t, clk, c, 8, 2_000_000, clock.Milliseconds(40))
	// Age the min_rtt filter beyond 10 seconds without a smaller sample.
	clk.Advance(clock.Seconds(11))
	c.ObserveRTT(clk.Now(), clock.Milliseconds(40))
	if c.State() != ProbeRTT {
		t.Fatalf("expected ProbeRTT after min_rtt expiry, got %v", c.State())
	}
	want := probeRTTCwndPackets * mss
	if c.Cwnd() != want {
		t.Fatalf("ProbeRTT cwnd = %d, want %d", c.Cwnd(), want)
	}
	clk.Advance(probeRTTDuration + clock.Milliseconds(1))
	driveRound(t, clk, c, 4, 2_000_000, clock.Milliseconds(40))
	if c.State() == ProbeRTT {
		t.Fatal("ProbeRTT must end after 200 ms")
	}
}

func TestBtlBwWindowMaxFilter(t *testing.T) {
	clk, c := newTestController()
	rates := []int64{1_000_000, 2_000_000, 1_500_000, 3_000_000}
	for _, r := range rates {
		driveRound(t, clk, c, 4, r, clock.Milliseconds(20))
	}
	if c.BtlBw() != 3_000_000 {
		t.Fatalf("btlBw filter = %d, want 3000000", c.BtlBw())
	}
}

func TestPacingGainByState(t *testing.T) {
	_, c := newTestController()
	if c.pacingGain() != startupPacingGain {
		t.Fatal("Startup pacing gain mismatch")
	}
	c.state = Drain
	if c.pacingGain() != drainPacingGain {
		t.Fatal("Drain pacing gain mismatch")
	}
	c.state = ProbeBW
	c.probePhase = Up
	if c.pacingGain() != probeBWGainUp {
		t.Fatal("ProbeBW Up pacing gain mismatch")
	}
	c.probePhase = Down
	if c.pacingGain() != probeBWGainDown {
		t.Fatal("ProbeBW Down pacing gain mismatch")
	}
}

func TestInflightLoLearnedAndDecays(t *testing.T) {
	clk, c := newTestController()
	// Reach ProbeBW.
	driveRound(t, clk, c, 16, 4_000_000, clock.Milliseconds(40))
	driveRound(t, clk, c, 16, 6_000_000, clock.Milliseconds(40))
	for i := 0; i < startupFullRounds+1; i++ {
		driveRound(t, clk, c, 16, 6_000_000, clock.Milliseconds(40))
	}
	for c.State() == Drain {
		driveRound(t, clk, c, 4, 6_000_000, clock.Milliseconds(40))
	}
	if c.State() != ProbeBW {
		t.Fatalf("expected ProbeBW, got %v", c.State())
	}
	// Inject a loss event in ProbeBW; inflight_lo must become positive while
	// cwnd still respects the minimum-window floor.
	now := clk.Now()
	for i := 0; i < 12; i++ {
		c.OnSent(now, mss)
	}
	for i := 0; i < 11; i++ {
		c.OnAcked(now, mss, 6_000_000)
	}
	// Drive the loss ratio past 2% with several lost packets while packets
	// remain in flight so the high/low water marks are sampled above the floor.
	for i := 0; i < 4; i++ {
		c.OnSent(now, mss)
	}
	for i := 0; i < 3; i++ {
		c.OnLost(now, mss)
	}
	if c.InflightLo() <= 0 {
		t.Fatal("inflight_lo should be learned after ProbeBW loss")
	}
	lo := c.InflightLo()
	// Clean rounds decay the lower bound back toward zero.
	for i := 0; i < 20; i++ {
		driveRound(t, clk, c, 4, 6_000_000, clock.Milliseconds(40))
	}
	if c.InflightLo() >= lo {
		t.Fatalf("inflight_lo must decay on clean rounds: before=%d after=%d",
			lo, c.InflightLo())
	}
	if c.Cwnd() < c.minCwnd() {
		t.Fatal("minimum window violated")
	}
}

func TestDeterministicReplay(t *testing.T) {
	run := func() (State, int, int64, uint64) {
		clk, c := newTestController()
		for r := 0; r < 8; r++ {
			driveRound(t, clk, c, 8, int64(500_000*(r+1)), clock.Milliseconds(30))
		}
		return c.State(), c.Cwnd(), c.PacingRate(), c.RoundCount()
	}
	s1, w1, p1, r1 := run()
	s2, w2, p2, r2 := run()
	a := [4]any{s1, w1, p1, r1}
	b := [4]any{s2, w2, p2, r2}
	if a != b {
		t.Fatalf("non-deterministic replay: %v vs %v", a, b)
	}
}
