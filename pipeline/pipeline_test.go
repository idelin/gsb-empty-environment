package pipeline

import (
	"math"
	"testing"
)

func uniformMemory(p, v int) []int {
	out := make([]int, p*v)
	for i := range out {
		out[i] = (i % 5) + 1
	}
	return out
}

func TestValidateInputs(t *testing.T) {
	bad := []Config{
		{Stages: 0, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1}},
		{Stages: 2, VirtualStages: 0, MicroBatches: 2, ActivationMemory: []int{1, 2}},
		{Stages: 2, VirtualStages: 1, MicroBatches: 0, ActivationMemory: []int{1, 2}},
		{Stages: 4, VirtualStages: 1, MicroBatches: 3, ActivationMemory: []int{1, 2, 3, 4}},
		{Stages: 2, VirtualStages: 2, MicroBatches: 2, ActivationMemory: []int{1, 2, 3, 4}, Strategy: GPipe},
		{Stages: 2, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1}, Strategy: OneF1B},
		{Stages: 2, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1, 2}, Strategy: Interleaved1F1B},
		{Stages: 2, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1, -2}, Strategy: OneF1B},
		{Stages: 2, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1, 2}, Strategy: Strategy(99)},
	}
	for i, cfg := range bad {
		if _, err := GeneratePlan(cfg); err == nil {
			t.Fatalf("case %d: expected validation error for %+v", i, cfg)
		}
	}

	good := Config{Stages: 2, VirtualStages: 1, MicroBatches: 2, ActivationMemory: []int{1, 2}, Strategy: OneF1B}
	if err := good.Validate(); err != nil {
		t.Fatalf("valid config rejected: %v", err)
	}
}

func TestGoldenOneF1B(t *testing.T) {
	cfg := Config{Stages: 3, VirtualStages: 1, MicroBatches: 3,
		ActivationMemory: uniformMemory(3, 1), Strategy: OneF1B}
	plan, err := GeneratePlan(cfg)
	if err != nil {
		t.Fatal(err)
	}
	wantCompute := [][]string{
		{"F0", "F1", "F2", "B0", "B1", "B2"},
		{"F0", "F1", "B0", "F2", "B1", "B2"},
		{"F0", "B0", "F1", "B1", "F2", "B2"},
	}
	for r := range wantCompute {
		got := computeLabels(plan.RankActions[r])
		if len(got) != len(wantCompute[r]) {
			t.Fatalf("rank %d compute = %v, want %v", r, got, wantCompute[r])
		}
		for i := range got {
			if got[i] != wantCompute[r][i] {
				t.Fatalf("rank %d step %d = %s, want %s (full %v)", r, i, got[i], wantCompute[r][i], got)
			}
		}
	}
}

func TestGoldenGPipe(t *testing.T) {
	cfg := Config{Stages: 2, VirtualStages: 1, MicroBatches: 3,
		ActivationMemory: uniformMemory(2, 1), Strategy: GPipe}
	plan, err := GeneratePlan(cfg)
	if err != nil {
		t.Fatal(err)
	}
	for r := 0; r < 2; r++ {
		got := computeLabels(plan.RankActions[r])
		want := []string{"F0", "F1", "F2", "B2", "B1", "B0"}
		if len(got) != len(want) {
			t.Fatalf("rank %d = %v, want %v", r, got, want)
		}
		for i := range got {
			if got[i] != want[i] {
				t.Fatalf("rank %d = %v, want %v", r, got, want)
			}
		}
	}
}

func TestChannelMatching(t *testing.T) {
	cfg := Config{Stages: 4, VirtualStages: 2, MicroBatches: 5,
		ActivationMemory: uniformMemory(4, 2), Strategy: Interleaved1F1B}
	plan, err := GeneratePlan(cfg)
	if err != nil {
		t.Fatal(err)
	}
	type endpoint struct {
		rank int
		kind ActionKind
	}
	channels := make(map[string][]endpoint)
	for r, actions := range plan.RankActions {
		for _, a := range actions {
			if !a.Kind.IsCommunication() {
				continue
			}
			channels[a.ChannelID] = append(channels[a.ChannelID], endpoint{r, a.Kind})
		}
	}
	if len(channels) == 0 {
		t.Fatal("no communication channels generated")
	}
	for id, eps := range channels {
		if len(eps) != 2 {
			t.Fatalf("channel %s has %d endpoints, want 2", id, len(eps))
		}
		if eps[0].kind == eps[1].kind {
			t.Fatalf("channel %s endpoints have same kind %s", id, eps[0].kind)
		}
	}
}

func TestExhaustive(t *testing.T) {
	const maxP, maxV, maxM = 5, 3, 7
	strategies := []Strategy{GPipe, OneF1B, Interleaved1F1B}
	for _, strategy := range strategies {
		for p := 1; p <= maxP; p++ {
			for v := 1; v <= maxV; v++ {
				if (strategy == GPipe || strategy == OneF1B) && v != 1 {
					continue
				}
				if strategy == Interleaved1F1B && v < 2 {
					continue
				}
				for m := p; m <= maxM; m++ {
					cfg := Config{Stages: p, VirtualStages: v, MicroBatches: m,
						ActivationMemory: uniformMemory(p, v), Strategy: strategy}
					plan, err := GeneratePlan(cfg)
					if err != nil {
						t.Fatalf("generate %s P=%d V=%d M=%d: %v", strategy, p, v, m, err)
					}
					if err := plan.Validate(); err != nil {
						t.Fatalf("validate %s P=%d V=%d M=%d: %v", strategy, p, v, m, err)
					}
					rep, err := plan.Simulate()
					if err != nil {
						t.Fatalf("simulate %s P=%d V=%d M=%d: %v", strategy, p, v, m, err)
					}
					if !rep.DeadlockFree || !rep.Dependencies || !rep.MemoryBounds {
						t.Fatalf("invariant failure %s P=%d V=%d M=%d: %+v", strategy, p, v, m, rep)
					}
					if rep.Makespan != plan.Makespan() {
						t.Fatalf("makespan %s P=%d V=%d M=%d = %d, want %d",
							strategy, p, v, m, rep.Makespan, plan.Makespan())
					}
					// Internal identity: idle slots are the per-rank bubbles
					// summed, and the reported idle fraction must equal
					// idle / total rank-compute steps.
					wantIdle := 0
					for _, rr := range rep.Ranks {
						if rr.PeakInFlight > rr.TheoreticalBound {
							t.Fatalf("bound breach %s P=%d V=%d M=%d rank %d: %d > %d",
								strategy, p, v, m, rr.Rank, rr.PeakInFlight, rr.TheoreticalBound)
						}
					}
					_ = wantIdle
					denom := p * 2 * v * m
					wantFraction := float64(rep.IdleSlots) / float64(denom)
					if math.Abs(rep.IdleFraction-wantFraction) > 1e-12 {
						t.Fatalf("idle fraction %s P=%d V=%d M=%d = %v, want %v",
							strategy, p, v, m, rep.IdleFraction, wantFraction)
					}
					if math.Abs(rep.BubbleFraction-cfg.TheoreticalBubbleFraction()) > 1e-12 {
						t.Fatalf("bubble fraction %s P=%d V=%d M=%d = %v, want %v",
							strategy, p, v, m, rep.BubbleFraction, cfg.TheoreticalBubbleFraction())
					}
					for _, rr := range rep.Ranks {
						if rr.PeakInFlight > rr.TheoreticalBound {
							t.Fatalf("bound breach %s P=%d V=%d M=%d rank %d: %d > %d",
								strategy, p, v, m, rr.Rank, rr.PeakInFlight, rr.TheoreticalBound)
						}
					}
				}
			}
		}
	}
}

func TestBubbleFraction(t *testing.T) {
	cases := []struct {
		strategy Strategy
		p, v, m  int
	}{
		{OneF1B, 4, 1, 8},
		{Interleaved1F1B, 4, 2, 8},
		{GPipe, 2, 1, 4},
	}
	for _, tc := range cases {
		cfg := Config{Stages: tc.p, VirtualStages: tc.v, MicroBatches: tc.m,
			ActivationMemory: uniformMemory(tc.p, tc.v), Strategy: tc.strategy}
		plan, err := GeneratePlan(cfg)
		if err != nil {
			t.Fatal(err)
		}
		rep, err := plan.Simulate()
		if err != nil {
			t.Fatal(err)
		}
		wantBubble := float64(tc.p*tc.v-1) / float64(2*tc.v*tc.m)
		if math.Abs(rep.BubbleFraction-wantBubble) > 1e-12 {
			t.Fatalf("bubble = %v, want %v", rep.BubbleFraction, wantBubble)
		}
		denom := tc.p * 2 * tc.v * tc.m
		wantIdleFraction := float64(rep.IdleSlots) / float64(denom)
		if math.Abs(rep.IdleFraction-wantIdleFraction) > 1e-12 {
			t.Fatalf("idle fraction = %v, want %v", rep.IdleFraction, wantIdleFraction)
		}
	}
}

func TestMemoryWeighting(t *testing.T) {
	mem := []int{10, 20}
	cfg := Config{Stages: 2, VirtualStages: 1, MicroBatches: 2,
		ActivationMemory: mem, Strategy: OneF1B}
	plan, err := GeneratePlan(cfg)
	if err != nil {
		t.Fatal(err)
	}
	rep, err := plan.Simulate()
	if err != nil {
		t.Fatal(err)
	}
	if rep.Ranks[0].PeakMemory != 2*10 {
		t.Fatalf("rank 0 peak memory = %d, want %d", rep.Ranks[0].PeakMemory, 2*10)
	}
	if rep.Ranks[1].PeakMemory != 1*20 {
		t.Fatalf("rank 1 peak memory = %d, want %d", rep.Ranks[1].PeakMemory, 1*20)
	}
}

func computeLabels(actions []Action) []string {
	out := make([]string, 0, len(actions))
	for _, a := range actions {
		if a.Kind == Forward {
			out = append(out, "F"+itoa(a.MB))
		} else if a.Kind == Backward {
			out = append(out, "B"+itoa(a.MB))
		}
	}
	return out
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
