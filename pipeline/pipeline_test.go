package pipeline

import (
	"errors"
	"strings"
	"testing"
)

func mustSched(t *testing.T, cfg Config) *Schedule {
	t.Helper()
	s, err := Generate(cfg)
	if err != nil {
		t.Fatalf("Generate: %v", err)
	}
	if err := VerifyCausalOrder(s); err != nil {
		t.Fatalf("VerifyCausalOrder: %v", err)
	}
	return s
}

// checkEndToEnd verifies deadlock-free completion of all M*V forwards and
// backwards per rank, plus warmup/steady/cooldown and peak-activation
// cross-checks against the theoretical formulas.
func checkEndToEnd(t *testing.T, cfg Config, wantWarmup []int) *Report {
	t.Helper()
	s := mustSched(t, cfg)
	for r := 0; r < cfg.P; r++ {
		if s.Warmup[r] != wantWarmup[r] {
			t.Errorf("rank %d warmup = %d, want %d", r, s.Warmup[r], wantWarmup[r])
		}
		if cfg.M%cfg.P == 0 {
			if s.Warmup[r] != TheoreticalWarmup(cfg.P, cfg.V, cfg.M, r) {
				t.Errorf("rank %d warmup %d != theoretical %d", r, s.Warmup[r], TheoreticalWarmup(cfg.P, cfg.V, cfg.M, r))
			}
			if s.Cooldown[r] != s.Warmup[r] {
				t.Errorf("rank %d cooldown %d != warmup %d", r, s.Cooldown[r], s.Warmup[r])
			}
		}
		if s.Steady[r]+s.Warmup[r] != s.Total {
			t.Errorf("rank %d bad phase split: warmup=%d steady=%d total=%d",
				r, s.Warmup[r], s.Steady[r], s.Total)
		}
	}
	rep, err := Analyze(s) // runs Simulate and cross-checks analytic/simulated/theoretical peaks
	if err != nil {
		t.Fatalf("Analyze: %v", err)
	}
	for r := 0; r < cfg.P; r++ {
		if rep.Sim.FwdCount[r] != cfg.M*cfg.V || rep.Sim.BwdCount[r] != cfg.M*cfg.V {
			t.Errorf("rank %d executed fwd=%d bwd=%d, want %d each",
				r, rep.Sim.FwdCount[r], rep.Sim.BwdCount[r], cfg.M*cfg.V)
		}
		if cfg.M%cfg.P == 0 && rep.Ranks[r].PeakInFlight != TheoreticalPeakInFlight(cfg.P, cfg.V, cfg.M, r) {
			t.Errorf("rank %d peak in-flight %d != theoretical %d",
				r, rep.Ranks[r].PeakInFlight, TheoreticalPeakInFlight(cfg.P, cfg.V, cfg.M, r))
		}
	}
	if rep.Makespan <= 0 {
		t.Errorf("non-positive makespan %g", rep.Makespan)
	}
	return rep
}

func TestInterleavedP4V2M8(t *testing.T) {
	cfg := Config{P: 4, V: 2, M: 8}
	// warmup_r = (P-1-r)*2 + (V-1)*P = 10, 8, 6, 4
	rep := checkEndToEnd(t, cfg, []int{10, 8, 6, 4})
	// Peak in-flight = warmup+1 on every rank (steady > 0).
	for r, want := range []int{11, 9, 7, 5} {
		if rep.Ranks[r].PeakInFlight != want {
			t.Errorf("rank %d peak in-flight = %d, want %d", r, rep.Ranks[r].PeakInFlight, want)
		}
	}
	inter, base, err := CompareBubble(cfg)
	if err != nil {
		t.Fatalf("CompareBubble: %v", err)
	}
	t.Logf("makespan=%g bubble: interleaved=%.4f baseline(V=1)=%.4f", rep.Makespan, inter, base)
	if inter >= base {
		t.Errorf("interleaved bubble %.4f not below baseline %.4f", inter, base)
	}
	if inter >= base/1.5 {
		t.Errorf("bubble reduction too small: interleaved=%.4f baseline=%.4f", inter, base)
	}
}

func TestInterleavedP4V3M12(t *testing.T) {
	cfg := Config{P: 4, V: 3, M: 12}
	// warmup_r = (P-1-r)*2 + (V-1)*P = 14, 12, 10, 8
	rep := checkEndToEnd(t, cfg, []int{14, 12, 10, 8})
	for r, want := range []int{15, 13, 11, 9} {
		if rep.Ranks[r].PeakInFlight != want {
			t.Errorf("rank %d peak in-flight = %d, want %d", r, rep.Ranks[r].PeakInFlight, want)
		}
	}
	inter, base, err := CompareBubble(cfg)
	if err != nil {
		t.Fatalf("CompareBubble: %v", err)
	}
	t.Logf("makespan=%g bubble: interleaved=%.4f baseline(V=1)=%.4f", rep.Makespan, inter, base)
	if inter >= base {
		t.Errorf("interleaved bubble %.4f not below baseline %.4f", inter, base)
	}
	if inter >= base/2 {
		t.Errorf("V=3 bubble reduction too small: interleaved=%.4f baseline=%.4f", inter, base)
	}
}

// TestWrapAroundHop checks the physical ring hop rank P-1 -> rank 0 that
// stitches virtual chunk v to v+1, in both forward and backward directions.
func TestWrapAroundHop(t *testing.T) {
	s := mustSched(t, Config{P: 4, V: 2, M: 8})
	has := func(r int, op Op, chunk, peer int) bool {
		for _, in := range s.Ranks[r] {
			if in.Op == op && in.Chunk == chunk && in.Peer == peer {
				return true
			}
		}
		return false
	}
	// Forward: rank 3 sends its v=0 activation (global chunk 3) to rank 0,
	// which receives it as the input of its v=1 chunk (global chunk 4).
	if !has(3, OpSendFwd, 0, 0) {
		t.Error("rank 3 missing SEND_FWD(v=0, peer=0) wrap hop")
	}
	if !has(0, OpRecvFwd, 1, 3) {
		t.Error("rank 0 missing RECV_FWD(v=1, peer=3) wrap hop")
	}
	// Backward: rank 0 sends the v=1 gradient back to rank 3.
	if !has(0, OpSendBwd, 1, 3) {
		t.Error("rank 0 missing SEND_BWD(v=1, peer=3) wrap hop")
	}
	if !has(3, OpRecvBwd, 0, 0) {
		t.Error("rank 3 missing RECV_BWD(v=0, peer=0) wrap hop")
	}
	// Rank 0's v=0 chunk is the global source: no forward receive at v=0.
	for _, in := range s.Ranks[0] {
		if in.Op == OpRecvFwd && in.Chunk == 0 {
			t.Error("rank 0 must not RECV_FWD for its v=0 source chunk")
		}
	}
	// Rank 3's v=1 chunk is the global sink: no forward send at v=1.
	for _, in := range s.Ranks[3] {
		if in.Op == OpSendFwd && in.Chunk == 1 {
			t.Error("rank 3 must not SEND_FWD for its v=1 sink chunk")
		}
	}
}

// TestNonMultipleMicrobatches covers M not divisible by P.
func TestNonMultipleMicrobatches(t *testing.T) {
	cfg := Config{P: 4, V: 2, M: 10}
	rep := checkEndToEnd(t, cfg, []int{10, 8, 6, 4})
	for r := 0; r < cfg.P; r++ {
		if rep.Sim.FwdCount[r] != 20 {
			t.Errorf("rank %d fwd count %d, want 20", r, rep.Sim.FwdCount[r])
		}
	}
}

// TestDeadlockDetection removes one SEND_FWD so the peer blocks forever; the
// executor must report a DeadlockError instead of completing.
func TestDeadlockDetection(t *testing.T) {
	s := mustSched(t, Config{P: 4, V: 2, M: 8})
	last := -1
	for i, in := range s.Ranks[1] {
		if in.Op == OpSendFwd {
			last = i
		}
	}
	if last < 0 {
		t.Fatal("rank 1 has no SEND_FWD to remove")
	}
	s.Ranks[1] = append(s.Ranks[1][:last], s.Ranks[1][last+1:]...)
	_, err := Simulate(s)
	var dl *DeadlockError
	if !errors.As(err, &dl) {
		t.Fatalf("expected DeadlockError, got %v", err)
	}
	if len(dl.Blocked) == 0 {
		t.Fatal("DeadlockError reports no blocked ranks")
	}
	t.Logf("detected: %v", dl)
}

// TestMismatchDetection corrupts one receive tag; both the static verifier
// and the executor must reject the schedule.
func TestMismatchDetection(t *testing.T) {
	s := mustSched(t, Config{P: 4, V: 2, M: 8})
	for i, in := range s.Ranks[1] {
		if in.Op == OpRecvFwd {
			s.Ranks[1][i].Micro = (in.Micro + 1) % s.Config.M
			break
		}
	}
	if err := VerifyCausalOrder(s); err == nil {
		t.Error("VerifyCausalOrder accepted a corrupted receive tag")
	}
	if _, err := Simulate(s); err == nil {
		t.Error("Simulate accepted a corrupted receive tag")
	}
}

// TestCausalViolationDetection swaps a FWD ahead of its RECV_FWD.
func TestCausalViolationDetection(t *testing.T) {
	s := mustSched(t, Config{P: 4, V: 2, M: 8})
	ins := s.Ranks[1]
	for i := 0; i+1 < len(ins); i++ {
		if ins[i].Op == OpRecvFwd && ins[i+1].Op == OpFwd &&
			ins[i].Micro == ins[i+1].Micro && ins[i].Chunk == ins[i+1].Chunk {
			ins[i], ins[i+1] = ins[i+1], ins[i]
			break
		}
	}
	err := VerifyCausalOrder(s)
	if err == nil || !strings.Contains(err.Error(), "before its RECV_FWD") {
		t.Errorf("expected RECV_FWD causal violation, got %v", err)
	}
}

// TestSingleRank covers P=1: no communication at all, zero bubble.
func TestSingleRank(t *testing.T) {
	s := mustSched(t, Config{P: 1, V: 3, M: 4})
	for r, ins := range s.Ranks {
		for _, in := range ins {
			if in.Op != OpFwd && in.Op != OpBwd {
				t.Fatalf("rank %d has comm op %s with P=1", r, in)
			}
		}
	}
	rep, err := Analyze(s)
	if err != nil {
		t.Fatalf("Analyze: %v", err)
	}
	if rep.BubbleFrac != 0 {
		t.Errorf("P=1 bubble fraction = %g, want 0", rep.BubbleFrac)
	}
}

// TestCostsAndMemory exercises non-uniform chunk costs, activation memory and
// communication latency, checking exact busy-time and peak-memory accounting.
func TestCostsAndMemory(t *testing.T) {
	cfg := Config{
		P: 4, V: 2, M: 8,
		FwdTime:  []float64{1, 3},
		BwdTime:  []float64{2, 6},
		ActMem:   []float64{4, 10},
		CommTime: 0.5,
	}
	rep := checkEndToEnd(t, cfg, []int{10, 8, 6, 4})
	wantBusy := 8 * (1 + 3 + 2 + 6) // M * sum(fwd+bwd)
	for r := 0; r < cfg.P; r++ {
		if rep.Ranks[r].Busy != float64(wantBusy) {
			t.Errorf("rank %d busy = %g, want %d", r, rep.Ranks[r].Busy, wantBusy)
		}
	}
	// Rank 3 (warmup=4): its 4 warmup forwards are the v=0 chunks of
	// microbatches 0..3, then steady alternates; the analytic and simulated
	// peak memories already cross-checked inside Analyze. Peak count is 5.
	if rep.Ranks[3].PeakInFlight != 5 {
		t.Errorf("rank 3 peak = %d, want 5", rep.Ranks[3].PeakInFlight)
	}
	if rep.Ranks[3].PeakActMem <= 0 {
		t.Errorf("rank 3 peak memory not tracked: %g", rep.Ranks[3].PeakActMem)
	}
}

// TestParityStagger documents and pins the even/odd ordering of the fused
// steady-state SEND_FWD/RECV_BWD pair.
func TestParityStagger(t *testing.T) {
	s := mustSched(t, Config{P: 4, V: 2, M: 8})
	for r := 0; r < 4; r++ {
		ins := s.Ranks[r]
		for i := 0; i+1 < len(ins); i++ {
			a, b := ins[i], ins[i+1]
			if a.Op == OpSendFwd && b.Op == OpRecvBwd && r%2 == 1 {
				t.Errorf("odd rank %d sends before recv in steady pair", r)
			}
			if a.Op == OpRecvBwd && b.Op == OpSendFwd && r%2 == 0 {
				t.Errorf("even rank %d recvs before send in steady pair", r)
			}
		}
	}
}
