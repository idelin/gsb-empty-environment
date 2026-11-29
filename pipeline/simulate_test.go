package pipeline_test

import (
	"math"
	"strings"
	"testing"
	"time"

	"prescreen.local/ps-635db202e7/pipeline"
)

func mustSimulate(t *testing.T, p, v, m int) (*pipeline.Schedule, *pipeline.Result) {
	t.Helper()
	s := mustGenerate(t, p, v, m)
	res, err := pipeline.Simulate(s, pipeline.DefaultSimOptions())
	if err != nil {
		t.Fatalf("Simulate(P=%d,V=%d,M=%d): %v", p, v, m, err)
	}
	return s, res
}

// TestZeroDeadlockExecution runs all required configurations end to end;
// Simulate itself fails on any deadlock, message mismatch, ordering
// violation, or activation leak.
func TestZeroDeadlockExecution(t *testing.T) {
	for _, c := range configs {
		s, res := mustSimulate(t, c.P, c.V, c.M)
		total := c.M * c.V
		if len(res.Events) != 2*c.P*total {
			t.Errorf("(P=%d,V=%d,M=%d): %d events, want %d",
				c.P, c.V, c.M, len(res.Events), 2*c.P*total)
		}
		if res.MessagesSent == 0 || res.MessagesSent != res.MessagesRecv {
			t.Errorf("(P=%d,V=%d,M=%d): sent=%d recv=%d",
				c.P, c.V, c.M, res.MessagesSent, res.MessagesRecv)
		}
		// The measured bubble overhead must equal the theoretical
		// interleaved-1F1B bubble (P-1)/(V*M) exactly.
		if diff := math.Abs(res.BubbleOverhead - s.TheoreticalBubbleRate()); diff > 1e-9 {
			t.Errorf("(P=%d,V=%d,M=%d): bubble overhead %.6f != theoretical (P-1)/(V*M)=%.6f",
				c.P, c.V, c.M, res.BubbleOverhead, s.TheoreticalBubbleRate())
		}
		for r := 0; r < c.P; r++ {
			if res.Ranks[r].BusyTime != total*3 {
				t.Errorf("rank %d: busy=%d, want %d", r, res.Ranks[r].BusyTime, total*3)
			}
			if res.Ranks[r].FinishTime > res.Makespan {
				t.Errorf("rank %d: finish %d > makespan %d", r, res.Ranks[r].FinishTime, res.Makespan)
			}
		}
		t.Logf("(P=%d,V=%d,M=%d): makespan=%d bubbleRate=%.4f bubbleOverhead=%.4f theoretical=%.4f",
			c.P, c.V, c.M, res.Makespan, res.BubbleRate, res.BubbleOverhead, s.TheoreticalBubbleRate())
	}
}

// TestMicrobatchChunkOrder explicitly re-verifies, from the recorded
// events, that every microbatch flows forward through chunks 0 -> P*V-1
// and backward through P*V-1 -> 0.
func TestMicrobatchChunkOrder(t *testing.T) {
	for _, c := range configs {
		_, res := mustSimulate(t, c.P, c.V, c.M)
		chunks := c.P * c.V
		type evKey struct {
			mb, chunk int
			backward  bool
		}
		evs := make(map[evKey]pipeline.Event, len(res.Events))
		for _, e := range res.Events {
			evs[evKey{e.Microbatch, e.Chunk, e.Backward}] = e
		}
		for m := 0; m < c.M; m++ {
			for ch := 1; ch < chunks; ch++ {
				prev, cur := evs[evKey{m, ch - 1, false}], evs[evKey{m, ch, false}]
				if cur.Start < prev.End {
					t.Errorf("(P=%d,V=%d,M=%d) m=%d: fwd chunk %d starts %d before chunk %d ends %d",
						c.P, c.V, c.M, m, ch, cur.Start, ch-1, prev.End)
				}
			}
			for ch := chunks - 2; ch >= 0; ch-- {
				next, cur := evs[evKey{m, ch + 1, true}], evs[evKey{m, ch, true}]
				if cur.Start < next.End {
					t.Errorf("(P=%d,V=%d,M=%d) m=%d: bwd chunk %d starts %d before chunk %d ends %d",
						c.P, c.V, c.M, m, ch, cur.Start, ch+1, next.End)
				}
			}
		}
	}
}

// TestPeakInflightBound asserts the per-rank peak of simultaneously
// unreleased activations exactly matches the theoretical bound
// min(warmup+1, M*V), and that no activation leaks.
func TestPeakInflightBound(t *testing.T) {
	for _, c := range configs {
		s, res := mustSimulate(t, c.P, c.V, c.M)
		for r := 0; r < c.P; r++ {
			bound := s.PeakInflightBound(r)
			if got := res.Ranks[r].PeakInflight; got != bound {
				t.Errorf("(P=%d,V=%d,M=%d) rank %d: peak in-flight=%d, want bound %d (warmup=%d)",
					c.P, c.V, c.M, r, got, bound, s.Ranks[r].Warmup)
			}
		}
	}
}

// TestGradientAccumulation asserts every virtual chunk of every rank
// accumulates exactly M gradients (and runs M forwards).
func TestGradientAccumulation(t *testing.T) {
	for _, c := range configs {
		_, res := mustSimulate(t, c.P, c.V, c.M)
		for r := 0; r < c.P; r++ {
			for v := 0; v < c.V; v++ {
				if got := res.Ranks[r].BackwardPerChunk[v]; got != c.M {
					t.Errorf("(P=%d,V=%d,M=%d) rank %d chunk %d: %d gradients, want %d",
						c.P, c.V, c.M, r, v, got, c.M)
				}
				if got := res.Ranks[r].ForwardPerChunk[v]; got != c.M {
					t.Errorf("(P=%d,V=%d,M=%d) rank %d chunk %d: %d forwards, want %d",
						c.P, c.V, c.M, r, v, got, c.M)
				}
			}
		}
	}
}

// TestBubbleRateDecrease verifies that interleaving significantly reduces
// the pipeline bubble, with the overhead scaling as 1/V, matching the
// theoretical (P-1)/(V*M) behavior.
func TestBubbleRateDecrease(t *testing.T) {
	pairs := []struct {
		p, m   int
		v1, v2 int
		maxRel float64 // v2 overhead must be < maxRel * v1 overhead
	}{
		{4, 8, 1, 2, 0.60},  // expect ~1/2
		{4, 12, 1, 3, 0.45}, // expect ~1/3
		{8, 16, 1, 2, 0.60}, // expect ~1/2
	}
	for _, tc := range pairs {
		_, base := mustSimulate(t, tc.p, tc.v1, tc.m)
		_, inter := mustSimulate(t, tc.p, tc.v2, tc.m)
		if base.BubbleOverhead <= 0 {
			t.Fatalf("(P=%d,V=%d,M=%d): non-positive base overhead", tc.p, tc.v1, tc.m)
		}
		rel := inter.BubbleOverhead / base.BubbleOverhead
		if rel >= tc.maxRel {
			t.Errorf("(P=%d,M=%d): V=%d overhead %.4f not significantly below V=%d overhead %.4f (ratio %.3f >= %.2f)",
				tc.p, tc.m, tc.v2, inter.BubbleOverhead, tc.v1, base.BubbleOverhead, rel, tc.maxRel)
		}
		// 1/V scaling: overhead(V) * V stays (nearly) constant.
		scaled := inter.BubbleOverhead * float64(tc.v2)
		if math.Abs(scaled-base.BubbleOverhead)/base.BubbleOverhead > 0.10 {
			t.Errorf("(P=%d,M=%d): 1/V scaling violated: overhead(V=%d)*%d=%.4f vs overhead(V=1)=%.4f",
				tc.p, tc.m, tc.v2, tc.v2, scaled, base.BubbleOverhead)
		}
		if inter.BubbleRate >= base.BubbleRate {
			t.Errorf("(P=%d,M=%d): bubble rate did not decrease: V=%d %.4f vs V=%d %.4f",
				tc.p, tc.m, tc.v2, inter.BubbleRate, tc.v1, base.BubbleRate)
		}
		t.Logf("(P=%d,M=%d): overhead V=%d %.4f -> V=%d %.4f (ratio %.3f, ideal %.3f)",
			tc.p, tc.m, tc.v1, base.BubbleOverhead, tc.v2, inter.BubbleOverhead, rel,
			float64(tc.v1)/float64(tc.v2))
	}
}

// TestTheoreticalBubbleRate checks the (P-1)/(V*M) formula itself.
func TestTheoreticalBubbleRate(t *testing.T) {
	s := mustGenerate(t, 4, 1, 8)
	if got, want := s.TheoreticalBubbleRate(), 3.0/8.0; got != want {
		t.Errorf("V=1: theoretical bubble %.4f, want %.4f", got, want)
	}
	prev := math.Inf(1)
	for _, v := range []int{1, 2, 3, 4} {
		s := mustGenerate(t, 4, v, 8)
		got := s.TheoreticalBubbleRate()
		if got >= prev {
			t.Errorf("theoretical bubble not decreasing: V=%d %.4f, previous %.4f", v, got, prev)
		}
		prev = got
	}
}

// TestDeadlockDetection corrupts a schedule by dropping one send and
// expects the simulator to report a deadlock with diagnostics.
func TestDeadlockDetection(t *testing.T) {
	s := mustGenerate(t, 4, 2, 8)
	ops := s.Ranks[0].Ops
	for i, op := range ops {
		if op.Kind == pipeline.OpSendFwd {
			s.Ranks[0].Ops = append(ops[:i:i], ops[i+1:]...)
			break
		}
	}
	opts := pipeline.DefaultSimOptions()
	opts.Timeout = 300 * time.Millisecond
	_, err := pipeline.Simulate(s, opts)
	if err == nil {
		t.Fatal("expected deadlock error, got nil")
	}
	if !strings.Contains(err.Error(), "deadlock") {
		t.Errorf("error does not mention deadlock: %v", err)
	}
}

// TestBackwardWithoutActivation ensures the simulator rejects schedules
// whose backward pass has no matching live forward activation.
func TestBackwardWithoutActivation(t *testing.T) {
	s := &pipeline.Schedule{
		P: 1, V: 1, M: 1,
		Ranks: []pipeline.RankSchedule{{
			Rank: 0,
			Ops:  []pipeline.Op{{Kind: pipeline.OpBwd, Chunk: 0, Microbatch: 0, Peer: -1}},
		}},
	}
	if _, err := pipeline.Simulate(s, pipeline.DefaultSimOptions()); err == nil ||
		!strings.Contains(err.Error(), "without a live activation") {
		t.Errorf("expected live-activation error, got %v", err)
	}
}
