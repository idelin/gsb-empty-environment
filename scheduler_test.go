package pagedattention

import (
	"errors"
	"math/rand"
	"testing"
)

func newTestScheduler(t *testing.T, cfg Config) *Scheduler {
	t.Helper()
	s, err := NewScheduler(cfg)
	if err != nil {
		t.Fatalf("new scheduler: %v", err)
	}
	return s
}

func assertSchedulerInvariant(t *testing.T, s *Scheduler) {
	t.Helper()
	if err := s.CheckInvariant(); err != nil {
		t.Fatalf("scheduler invariant: %v", err)
	}
	stats := s.Stats()
	if err := stats.GPU.Check(); err != nil {
		t.Fatalf("gpu conservation: %v", err)
	}
	if stats.CPU.Allocated+stats.CPU.Free != stats.CPU.Total {
		t.Fatalf("cpu conservation: %+v", stats.CPU)
	}
}

func stepOK(t *testing.T, s *Scheduler, budget int) *Batch {
	t.Helper()
	var (
		batch *Batch
		err   error
	)
	if budget > 0 {
		batch, err = s.StepWithBudget(budget)
	} else {
		batch, err = s.Step()
	}
	if err != nil {
		t.Fatalf("step: %v", err)
	}
	assertSchedulerInvariant(t, s)
	return batch
}

func TestSchedulerDecodeAndFinish(t *testing.T) {
	cfg := testConfig(2, 16, 8)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)
	g, err := s.AddRequest(Request{ID: "r", Prompt: tokensOf(1, 2, 3, 4), MaxNewTokens: 3})
	if err != nil {
		t.Fatal(err)
	}
	batch := stepOK(t, s, 16)
	if batch.NumBatchedTokens != 4 || len(batch.Prefill) != 1 {
		t.Fatalf("prefill batch: %+v", batch)
	}
	if g.Status() != GroupRunning || !g.PrefillDone() {
		t.Fatalf("group not running after prefill: %s", g.Status())
	}
	for i := 0; i < 3; i++ {
		batch = stepOK(t, s, 16)
		if len(batch.Decode) != 1 || batch.NumBatchedTokens != 1 {
			t.Fatalf("decode step %d: %+v", i, batch)
		}
	}
	if g.Status() != GroupFinished {
		t.Fatalf("group should finish, got %s", g.Status())
	}
	seq := g.Sequences[0]
	if seq.GeneratedTokens() != 3 || seq.ContextLen() != 7 {
		t.Fatalf("generated=%d context=%d", seq.GeneratedTokens(), seq.ContextLen())
	}
	stats := s.Stats()
	if stats.GPU.Allocated != 0 {
		t.Fatalf("finished request leaked gpu blocks: %+v", stats.GPU)
	}
}

func TestChunkedPrefillUsesBlockAlignedBudget(t *testing.T) {
	cfg := testConfig(4, 8, 0)
	s := newTestScheduler(t, cfg)
	g, err := s.AddRequest(Request{ID: "chunk", Prompt: tokensOf(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)})
	if err != nil {
		t.Fatal(err)
	}
	batch := stepOK(t, s, 3)
	if len(batch.Prefill) != 0 || g.Status() != GroupWaiting {
		t.Fatalf("budget smaller than a block must not admit: %+v", batch)
	}
	batch = stepOK(t, s, 4)
	if batch.NumBatchedTokens != 4 || len(batch.Prefill) != 1 ||
		batch.Prefill[0].Start != 0 || batch.Prefill[0].End != 4 {
		t.Fatalf("first chunk: %+v", batch)
	}
	batch = stepOK(t, s, 4)
	if batch.NumBatchedTokens != 4 || batch.Prefill[0].Start != 4 || batch.Prefill[0].End != 8 {
		t.Fatalf("second chunk: %+v", batch)
	}
	batch = stepOK(t, s, 4)
	if batch.NumBatchedTokens != 2 || batch.Prefill[0].Start != 8 || batch.Prefill[0].End != 10 {
		t.Fatalf("final partial chunk: %+v", batch)
	}
	if g.Status() != GroupFinished {
		t.Fatalf("prompt-only group should finish, got %s", g.Status())
	}
}

func TestPrefixCacheHitAcrossRequests(t *testing.T) {
	cfg := testConfig(4, 16, 8)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)
	prompt := tokensOf(1, 2, 3, 4, 5, 6, 7, 8)
	if _, err := s.AddRequest(Request{ID: "warm", Prompt: prompt}); err != nil {
		t.Fatal(err)
	}
	batch := stepOK(t, s, 16)
	if len(batch.Finished) != 1 {
		t.Fatalf("warm request should finish: %+v", batch)
	}
	if stats := s.Stats(); stats.GPU.Evictable != 2 {
		t.Fatalf("warm prefix should be evictable: %+v", stats.GPU)
	}

	longPrompt := append(append([]TokenID(nil), prompt...), tokensOf(9, 10, 11, 12)...)
	g, err := s.AddRequest(Request{ID: "hit", Prompt: longPrompt})
	if err != nil {
		t.Fatal(err)
	}
	batch = stepOK(t, s, 16)
	if batch.NumCachedTokens != 8 {
		t.Fatalf("expected 8 cached tokens, got %d", batch.NumCachedTokens)
	}
	if batch.NumBatchedTokens != 4 || len(batch.Prefill) != 1 {
		t.Fatalf("only uncached suffix should be computed: %+v", batch)
	}
	if batch.Prefill[0].CachedTokens != 8 || batch.Prefill[0].Start != 8 {
		t.Fatalf("prefill work lost cached offset: %+v", batch.Prefill[0])
	}
	if g.Status() != GroupFinished {
		t.Fatalf("hit request should finish, got %s", g.Status())
	}
}

func TestDecodeIsScheduledBeforeWaitingPrefill(t *testing.T) {
	cfg := testConfig(2, 16, 8)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)
	if _, err := s.AddRequest(Request{ID: "decode", Prompt: tokensOf(1, 2), MaxNewTokens: 4}); err != nil {
		t.Fatal(err)
	}
	stepOK(t, s, 16)
	if _, err := s.AddRequest(Request{ID: "prefill", Prompt: tokensOf(9, 10, 11, 12), MaxNewTokens: 1}); err != nil {
		t.Fatal(err)
	}
	batch := stepOK(t, s, 1)
	if len(batch.Decode) != 1 || len(batch.Prefill) != 0 || batch.NumBatchedTokens != 1 {
		t.Fatalf("decode must consume the only token before prefill: %+v", batch)
	}
}

func TestChunkedPrefillHighWaterPreemptsLowerGroup(t *testing.T) {
	cfg := testConfig(2, 3, 0)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)
	low, err := s.AddRequest(Request{
		ID: "prefill-low", Prompt: tokensOf(7), MaxNewTokens: 3, Priority: 0,
	})
	if err != nil {
		t.Fatal(err)
	}
	stepOK(t, s, 2)
	high, err := s.AddRequest(Request{
		ID: "prefill-high", Prompt: tokensOf(1, 2, 3, 4, 5, 6), Priority: 10,
	})
	if err != nil {
		t.Fatal(err)
	}
	batch := stepOK(t, s, 4)
	if len(batch.Decode) != 1 || len(batch.Prefill) != 1 {
		t.Fatalf("expected low decode plus high prefill: %+v", batch)
	}
	if high.Status() != GroupRunning || high.PrefillDone() {
		t.Fatalf("high group should be partially prefilled: %s", high.Status())
	}
	batch = stepOK(t, s, 3)
	if len(batch.Preemptions) != 1 || batch.Preemptions[0].Group != low ||
		batch.Preemptions[0].Mode != PreemptRecompute {
		t.Fatalf("expected lower prefill group to be preempted: %+v", batch.Preemptions)
	}
	if high.Status() != GroupRunning || high.Sequences[0].NumComputedTokens() < 4 {
		t.Fatalf("high prefill did not make progress after preemption: %s", high.Status())
	}
	if low.Status() != GroupWaiting || !low.IsResume() {
		t.Fatalf("low prefill should be urgent waiting: %s", low.Status())
	}
	stepOK(t, s, 2)
	if high.Status() != GroupFinished {
		t.Fatalf("high prefill should finish after another chunk: %s", high.Status())
	}
	if low.Status() != GroupWaiting {
		t.Fatalf("low should remain waiting when the budget is exhausted: %s", low.Status())
	}
	for i := 0; i < 4 && low.Status() != GroupFinished; i++ {
		stepOK(t, s, 4)
	}
	if low.Status() != GroupFinished {
		t.Fatalf("preempted prefill did not recover: %s", low.Status())
	}
}

func TestSingleSequenceCapacityGuardIsImmediate(t *testing.T) {
	cfg := testConfig(4, 2, 4)
	s := newTestScheduler(t, cfg)
	_, err := s.AddRequest(Request{ID: "too-long", Prompt: make([]TokenID, 9)})
	if !errors.Is(err, ErrSequenceTooLarge) {
		t.Fatalf("expected ErrSequenceTooLarge, got %v", err)
	}
	if stats := s.Stats(); stats.Waiting != 0 {
		t.Fatalf("rejected request was queued: %+v", stats)
	}
}

func TestImpossibleBeamGroupIsRejectedImmediately(t *testing.T) {
	cfg := testConfig(2, 5, 8)
	s := newTestScheduler(t, cfg)
	_, err := s.AddRequest(Request{
		ID:           "wide",
		Prompt:       tokensOf(1, 2),
		NumBeams:     3,
		MaxNewTokens: 4,
	})
	if !errors.Is(err, ErrGroupTooLarge) {
		t.Fatalf("expected ErrGroupTooLarge, got %v", err)
	}
	if stats := s.Stats(); stats.Waiting != 0 {
		t.Fatalf("rejected beam group was queued: %+v", stats)
	}
}

func TestRecomputeBeamGroupUsesConservativeAtomicBound(t *testing.T) {
	cfg := testConfig(4, 5, 16)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)
	_, err := s.AddRequest(Request{
		ID:           "recompute-wide",
		Prompt:       tokensOf(1, 2, 3, 4, 5, 6, 7, 8),
		NumBeams:     2,
		MaxNewTokens: 4,
	})
	if !errors.Is(err, ErrGroupTooLarge) {
		t.Fatalf("expected conservative ErrGroupTooLarge, got %v", err)
	}
}

func TestHighWaterAtomicBeamSwapAndSwapInPriority(t *testing.T) {
	cfg := testConfig(2, 6, 4)
	cfg.PreemptionMode = PreemptSwap
	s := newTestScheduler(t, cfg)

	high, err := s.AddRequest(Request{
		ID: "high", Prompt: tokensOf(1, 2), MaxNewTokens: 6, Priority: 10,
	})
	if err != nil {
		t.Fatal(err)
	}
	low, err := s.AddRequest(Request{
		ID: "low", Prompt: tokensOf(3, 4), MaxNewTokens: 4, NumBeams: 2, Priority: 0,
	})
	if err != nil {
		t.Fatal(err)
	}

	var batch *Batch
	for i := 0; i < 10; i++ {
		batch = stepOK(t, s, 16)
		if len(batch.Preemptions) != 0 {
			break
		}
	}
	if len(batch.Preemptions) != 1 || batch.Preemptions[0].Group != low ||
		batch.Preemptions[0].Mode != PreemptSwap {
		t.Fatalf("expected low-priority beam group swap preemption: %+v", batch.Preemptions)
	}
	if low.Status() != GroupSwapped {
		t.Fatalf("low group status=%s", low.Status())
	}
	wantCPU := make(map[BlockID]bool)
	for _, seq := range low.Sequences {
		if !seq.table.IsSwapped() || seq.table.GPUNumBlocks() != 0 {
			t.Fatalf("beam %s was not fully swapped: %+v", seq.ID, seq.table)
		}
		for _, ent := range seq.table.swapped {
			wantCPU[ent.cpuID] = true
		}
	}
	if batch.Preemptions[0].CPUSwapBlocks != len(wantCPU) {
		t.Fatalf("beam group must swap atomically, recorded=%d actual=%d",
			batch.Preemptions[0].CPUSwapBlocks, len(wantCPU))
	}
	if cpu := s.Stats().CPU; cpu.Allocated != len(wantCPU) {
		t.Fatalf("unexpected cpu usage: %+v", cpu)
	}
	if high.Status() != GroupRunning {
		t.Fatalf("high priority group should continue: %s", high.Status())
	}

	newcomer, err := s.AddRequest(Request{
		ID: "new", Prompt: tokensOf(7, 8), MaxNewTokens: 1, Priority: -50,
	})
	if err != nil {
		t.Fatal(err)
	}
	swappedIn := false
	for i := 0; i < 10; i++ {
		batch = stepOK(t, s, 1)
		if len(batch.SwapIns) != 0 {
			if len(batch.SwapIns) != 1 || batch.SwapIns[0] != low {
				t.Fatalf("unexpected swap-in set: %+v", batch.SwapIns)
			}
			swappedIn = true
			break
		}
		if newcomer.Status() != GroupWaiting {
			t.Fatalf("new request must wait behind swapped group, got %s", newcomer.Status())
		}
	}
	if !swappedIn {
		t.Fatal("low group was never swapped back in")
	}
	if newcomer.Status() != GroupWaiting {
		t.Fatalf("new request admitted before swapped group: %s", newcomer.Status())
	}
	if low.Status() != GroupRunning {
		t.Fatalf("low group should be running after swap-in: %s", low.Status())
	}
	if cpu := s.Stats().CPU; cpu.Allocated != 0 {
		t.Fatalf("cpu blocks leaked after swap-in: %+v", cpu)
	}

	batch = stepOK(t, s, 16)
	if len(batch.Decode) == 0 || batch.Decode[0].Group != low {
		t.Fatalf("swapped group must resume decode before newcomer: %+v", batch.Decode)
	}
}

func TestVictimSelectionUsesLowestPriorityThenLatestArrival(t *testing.T) {
	s := newTestScheduler(t, testConfig(2, 16, 16))
	makeGroup := func(id string, priority int, arrival uint64) *SequenceGroup {
		g := &SequenceGroup{
			ID:       id,
			Priority: priority,
			Arrival:  arrival,
			status:   GroupRunning,
			Sequences: []*Sequence{{
				ID: id + "#0",
			}},
		}
		g.Sequences[0].Group = g
		return g
	}
	target := makeGroup("target", 5, 1)
	lowOld := makeGroup("low-old", 0, 2)
	lowNew := makeGroup("low-new", 0, 4)
	mid := makeGroup("mid", 1, 3)
	s.running = []*SequenceGroup{target, lowOld, mid, lowNew}
	victim := s.chooseVictim(target, map[*SequenceGroup]bool{})
	if victim != lowNew {
		t.Fatalf("expected lowest-priority latest arrival %s, got %v", lowNew.ID, victim)
	}
	protected := map[*SequenceGroup]bool{lowNew: true}
	victim = s.chooseVictim(target, protected)
	if victim != lowOld {
		t.Fatalf("next victim should be the other low-priority group, got %v", victim)
	}
}

func TestHighWaterRecomputeFoldsOutputAndResumesFirst(t *testing.T) {
	cfg := testConfig(2, 4, 0)
	cfg.PreemptionMode = PreemptRecompute
	s := newTestScheduler(t, cfg)

	high, err := s.AddRequest(Request{
		ID: "high", Prompt: tokensOf(1, 2), MaxNewTokens: 4, Priority: 10,
	})
	if err != nil {
		t.Fatal(err)
	}
	low, err := s.AddRequest(Request{
		ID: "low", Prompt: tokensOf(3, 4), MaxNewTokens: 4, Priority: 0,
	})
	if err != nil {
		t.Fatal(err)
	}
	stepOK(t, s, 16)
	stepOK(t, s, 16)
	stepOK(t, s, 16)
	batch := stepOK(t, s, 1)
	if len(batch.Preemptions) != 1 || batch.Preemptions[0].Group != low ||
		batch.Preemptions[0].Mode != PreemptRecompute {
		t.Fatalf("expected recompute preemption: %+v", batch.Preemptions)
	}
	if low.Status() != GroupWaiting || !low.IsResume() {
		t.Fatalf("recompute victim should be urgent waiting: %s", low.Status())
	}
	seq := low.Sequences[0]
	if len(seq.Output) != 0 || len(seq.Prompt) != 4 || seq.GeneratedTokens() != 2 {
		t.Fatalf("generated tokens not folded into prompt: prompt=%v output=%v generated=%d",
			seq.Prompt, seq.Output, seq.GeneratedTokens())
	}
	if high.Status() != GroupRunning {
		t.Fatalf("high group should continue: %s", high.Status())
	}

	newcomer, err := s.AddRequest(Request{
		ID: "new", Prompt: tokensOf(9, 10), MaxNewTokens: 1, Priority: -20,
	})
	if err != nil {
		t.Fatal(err)
	}
	batch = stepOK(t, s, 3)
	if len(batch.Prefill) == 0 || batch.Prefill[0].Group != low {
		t.Fatalf("urgent recompute should prefill before newcomer: %+v", batch.Prefill)
	}
	if newcomer.Status() != GroupWaiting {
		t.Fatalf("newcomer should not leapfrog recompute: %s", newcomer.Status())
	}
	batch = stepOK(t, s, 16)
	if low.PrefillDone() == false {
		t.Fatalf("low group did not finish recompute prefill: %+v", low)
	}
	if low.Sequences[0].GeneratedTokens() != 2 {
		t.Fatalf("recompute reset lifetime generated count")
	}
}

func TestRandomizedConservationAndRecovery(t *testing.T) {
	for _, mode := range []PreemptionMode{PreemptSwap, PreemptRecompute} {
		mode := mode
		t.Run(mode.String(), func(t *testing.T) {
			cfg := testConfig(4, 12, 32)
			cfg.MaxNumBatchedTokens = 14
			cfg.PreemptionMode = mode
			s := newTestScheduler(t, cfg)
			rng := rand.New(rand.NewSource(20261130 + int64(mode)))

			accepted := 0
			systemPrompt := tokensOf(1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4)
			for i := 0; i < 120; i++ {
				promptLen := 1 + rng.Intn(10)
				maxNew := rng.Intn(8)
				var prompt []TokenID
				if i%3 == 0 {
					prompt = append([]TokenID(nil), systemPrompt...)
					for j := 0; j < promptLen; j++ {
						prompt = append(prompt, TokenID(100+rng.Intn(8)))
					}
				} else {
					prompt = make([]TokenID, promptLen)
					for j := range prompt {
						prompt[j] = TokenID(rng.Intn(8))
					}
				}
				_, err := s.AddRequest(Request{
					ID:           "r" + string(rune('A'+i%26)) + string(rune('0'+i/26)),
					Prompt:       prompt,
					NumBeams:     1 + rng.Intn(3),
					MaxNewTokens: maxNew,
					Priority:     rng.Intn(5),
				})
				if err == nil {
					accepted++
				} else if !errors.Is(err, ErrSequenceTooLarge) && !errors.Is(err, ErrGroupTooLarge) {
					t.Fatalf("add request: %v", err)
				}
			}

			sawPreemption := false
			sawSwapIn := false
			sawCacheHit := false
			for step := 0; step < 8000; step++ {
				budget := 1 + rng.Intn(16)
				batch, err := s.StepWithBudget(budget)
				if err != nil {
					t.Fatalf("step %d: %v", step, err)
				}
				sawPreemption = sawPreemption || len(batch.Preemptions) != 0
				sawSwapIn = sawSwapIn || len(batch.SwapIns) != 0
				sawCacheHit = sawCacheHit || batch.NumCachedTokens != 0
				assertSchedulerInvariant(t, s)
				if batch.NumBatchedTokens > budget {
					t.Fatalf("step %d exceeded budget: %d > %d", step, batch.NumBatchedTokens, budget)
				}
				stats := s.Stats()
				if stats.Finished == accepted && stats.Waiting == 0 &&
					stats.Running == 0 && stats.Swapped == 0 {
					if !sawPreemption || !sawCacheHit {
						t.Fatalf("stress did not exercise preemption/cache: preempt=%v cache=%v",
							sawPreemption, sawCacheHit)
					}
					if mode == PreemptSwap && !sawSwapIn {
						t.Fatalf("swap stress never restored a swapped group")
					}
					return
				}
			}
			for _, g := range s.RunningGroups() {
				t.Logf("stuck running %s prio=%d prefill=%v done=%v",
					g.ID, g.Priority, g.PrefillDone(), groupDone(g))
				for _, seq := range g.Sequences {
					t.Logf("  seq %s ctx=%d gen=%d max=%d blocks=%d prefill=%v finished=%v",
						seq.ID, seq.ContextLen(), seq.GeneratedTokens(), seq.MaxNewTokens,
						seq.table.NumBlocks(), seq.PrefillDone(), seq.Finished())
				}
			}
			for _, g := range s.WaitingGroups() {
				t.Logf("waiting %s prio=%d resume=%v prefill=%v", g.ID, g.Priority, g.IsResume(), g.PrefillDone())
			}
			t.Fatalf("simulation did not quiesce: %+v", s.Stats())
		})
	}
}
