package scheduler

import (
	"fmt"
	"math/rand"
	"reflect"
	"testing"
)

type planChecker struct {
	t           *testing.T
	cfg         Config
	totalBlocks int
}

func newPlanChecker(t *testing.T, cfg Config) *planChecker {
	t.Helper()
	normalized, err := normalizeConfig(cfg)
	if err != nil {
		t.Fatalf("normalize config: %v", err)
	}
	return &planChecker{t: t, cfg: normalized}
}

func (c *planChecker) check(s *Scheduler, plan StepPlan) {
	c.t.Helper()

	if plan.UsedTokens > c.cfg.MaxNumBatchedTokens {
		c.t.Fatalf(
			"iteration %d used %d tokens, budget %d",
			plan.Iteration,
			plan.UsedTokens,
			c.cfg.MaxNumBatchedTokens,
		)
	}
	if plan.UsedSeqs != len(plan.Items) {
		c.t.Fatalf("iteration %d UsedSeqs=%d, items=%d", plan.Iteration, plan.UsedSeqs, len(plan.Items))
	}
	if plan.UsedSeqs > c.cfg.MaxNumSeqs {
		c.t.Fatalf(
			"iteration %d used %d sequences, limit %d",
			plan.Iteration,
			plan.UsedSeqs,
			c.cfg.MaxNumSeqs,
		)
	}

	seen := make(map[string]bool)
	usedTokens := 0
	prefillSeen := false
	for _, item := range plan.Items {
		if item.RequestID == "" {
			c.t.Fatalf("iteration %d contains an empty request ID", plan.Iteration)
		}
		if seen[item.RequestID] {
			c.t.Fatalf("iteration %d schedules %q more than once", plan.Iteration, item.RequestID)
		}
		seen[item.RequestID] = true
		if item.NumTokens <= 0 {
			c.t.Fatalf("iteration %d schedules non-positive work for %q", plan.Iteration, item.RequestID)
		}
		if item.Phase == PhaseDecode {
			if prefillSeen {
				c.t.Fatalf("iteration %d schedules decode after prefill work", plan.Iteration)
			}
			if item.NumTokens != 1 {
				c.t.Fatalf("iteration %d decode for %q has %d tokens", plan.Iteration, item.RequestID, item.NumTokens)
			}
		}
		if item.Phase == PhasePrefill {
			prefillSeen = true
		}
		if item.PrefillOffsetAfter != item.StartToken+item.NumTokens {
			c.t.Fatalf(
				"iteration %d item %q has inconsistent offset: start %d, work %d, after %d",
				plan.Iteration,
				item.RequestID,
				item.StartToken,
				item.NumTokens,
				item.PrefillOffsetAfter,
			)
		}
		if item.PrefillOffsetAfter > item.ContextTokens {
			c.t.Fatalf(
				"iteration %d item %q prefetched %d of %d tokens",
				plan.Iteration,
				item.RequestID,
				item.PrefillOffsetAfter,
				item.ContextTokens,
			)
		}
		usedTokens += item.NumTokens
	}
	if usedTokens != plan.UsedTokens {
		c.t.Fatalf("iteration %d UsedTokens=%d, sum=%d", plan.Iteration, plan.UsedTokens, usedTokens)
	}

	for _, change := range plan.Reservations {
		if change.TotalBlocksBefore != c.totalBlocks {
			c.t.Fatalf(
				"iteration %d reservation chain starts at %d, expected %d",
				plan.Iteration,
				change.TotalBlocksBefore,
				c.totalBlocks,
			)
		}
		c.totalBlocks = change.TotalBlocksAfter
		if c.totalBlocks != change.TotalBlocksBefore+change.DeltaBlocks {
			c.t.Fatalf("iteration %d reservation delta mismatch", plan.Iteration)
		}
		if c.totalBlocks < 0 || c.totalBlocks > c.cfg.KVBlockCapacity {
			c.t.Fatalf(
				"iteration %d reservation total %d outside [0,%d]",
				plan.Iteration,
				c.totalBlocks,
				c.cfg.KVBlockCapacity,
			)
		}
		if change.RequestBlocksBefore+change.DeltaBlocks != change.RequestBlocksAfter {
			c.t.Fatalf("iteration %d request reservation delta mismatch", plan.Iteration)
		}
	}

	snapshot := s.Snapshot()
	if snapshot.AllocatedBlocks != c.totalBlocks {
		c.t.Fatalf(
			"iteration %d allocated %d blocks, reservation chain %d",
			plan.Iteration,
			snapshot.AllocatedBlocks,
			c.totalBlocks,
		)
	}
	if plan.AllocatedBlocks != snapshot.AllocatedBlocks {
		c.t.Fatalf("iteration %d plan/global block mismatch", plan.Iteration)
	}
	if snapshot.FreeBlocks < 0 || snapshot.FreeBlocks > c.cfg.KVBlockCapacity {
		c.t.Fatalf("iteration %d invalid free block count %d", plan.Iteration, snapshot.FreeBlocks)
	}

	requestBlocks := 0
	active := 0
	for _, state := range snapshot.Requests {
		requestBlocks += state.KVBlocks
		if state.State == StatePrefill || state.State == StateDecode {
			active++
		}
		if state.PrefillOffset > state.ContextTokens {
			c.t.Fatalf("request %q KV tokens exceed context", state.ID)
		}
		if state.State != StateFinished {
			wantBlocks := blocksForTokens(state.KVTokens, c.cfg.BlockSizeTokens)
			if state.KVBlocks != wantBlocks {
				c.t.Fatalf(
					"request %q has %d blocks for %d KV tokens with block size %d",
					state.ID,
					state.KVBlocks,
					state.KVTokens,
					c.cfg.BlockSizeTokens,
				)
			}
		}
	}
	if requestBlocks != snapshot.AllocatedBlocks {
		c.t.Fatalf(
			"iteration %d request blocks %d, allocated %d",
			plan.Iteration,
			requestBlocks,
			snapshot.AllocatedBlocks,
		)
	}
	if active > c.cfg.MaxNumSeqs {
		c.t.Fatalf("iteration %d has %d resident sequences, limit %d", plan.Iteration, active, c.cfg.MaxNumSeqs)
	}
	if plan.Empty() {
		for _, state := range snapshot.Requests {
			if state.State != StateFinished && state.ArrivalStep <= plan.Iteration {
				c.t.Fatalf(
					"iteration %d made no progress while %q was ready in state %s",
					plan.Iteration,
					state.ID,
					state.State,
				)
			}
		}
	}
}

func runToCompletion(t *testing.T, s *Scheduler, maxIterations int) []StepPlan {
	t.Helper()
	checker := newPlanChecker(t, s.Config())
	checker.totalBlocks = s.Snapshot().AllocatedBlocks
	plans := make([]StepPlan, 0)
	for !s.Done() {
		if len(plans) >= maxIterations {
			t.Fatalf("scheduler did not finish within %d iterations", maxIterations)
		}
		plan, err := s.Step()
		if err != nil {
			t.Fatalf("step %d: %v", len(plans), err)
		}
		checker.check(s, plan)
		plans = append(plans, plan)
	}
	if s.Stats().Finished != s.Stats().Submitted {
		t.Fatalf("finished %d of %d requests", s.Stats().Finished, s.Stats().Submitted)
	}
	return plans
}

func TestChunkedPrefillBoundariesAndHardBudget(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens: 8,
		MaxNumSeqs:          2,
		KVBlockCapacity:     32,
		BlockSizeTokens:     4,
		AgingInterval:       4,
	}
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(Request{
		ID:           "long",
		PromptTokens: 21,
		MaxNewTokens: 3,
		Priority:     1,
	}); err != nil {
		t.Fatal(err)
	}

	first, err := s.Step()
	if err != nil {
		t.Fatal(err)
	}
	second, err := s.Step()
	if err != nil {
		t.Fatal(err)
	}
	third, err := s.Step()
	if err != nil {
		t.Fatal(err)
	}

	wantChunks := []int{8, 8, 5}
	wantBlocks := []int{2, 2, 2}
	for i, plan := range []StepPlan{first, second, third} {
		if plan.UsedTokens != wantChunks[i] {
			t.Fatalf("chunk %d used %d tokens, want %d", i, plan.UsedTokens, wantChunks[i])
		}
		if len(plan.Items) != 1 {
			t.Fatalf("chunk %d has %d items, want 1", i, len(plan.Items))
		}
		item := plan.Items[0]
		if item.Phase != PhasePrefill || item.NumTokens != wantChunks[i] {
			t.Fatalf("chunk %d item = %+v", i, item)
		}
		if item.IsLastPrefillChunk != (i == 2) {
			t.Fatalf("chunk %d final flag = %v", i, item.IsLastPrefillChunk)
		}
		if item.KVBlocksAdded != wantBlocks[i] {
			t.Fatalf("chunk %d reserved %d blocks, want %d", i, item.KVBlocksAdded, wantBlocks[i])
		}
	}
	if first.Items[0].PrefillOffsetAfter != 8 ||
		second.Items[0].PrefillOffsetAfter != 16 ||
		third.Items[0].PrefillOffsetAfter != 21 {
		t.Fatalf("unexpected prefill offsets")
	}

	state, ok := s.Request("long")
	if !ok {
		t.Fatal("missing request state")
	}
	if state.State != StateDecode {
		t.Fatalf("state after final prefill = %s, want %s", state.State, StateDecode)
	}
	if state.GeneratedTokens != 0 {
		t.Fatalf("decode ran in the final prefill iteration: generated=%d", state.GeneratedTokens)
	}
	if state.KVBlocks != 6 {
		t.Fatalf("resident blocks = %d, want 6", state.KVBlocks)
	}

	plans := []StepPlan{first, second, third}
	rest := runToCompletion(t, s, 20)
	plans = append(plans, rest...)
	decodeSteps := 0
	for _, plan := range rest {
		for _, item := range plan.Items {
			if item.Phase == PhaseDecode {
				decodeSteps++
				if item.NumTokens != 1 {
					t.Fatalf("decode item has %d tokens", item.NumTokens)
				}
			}
		}
	}
	if decodeSteps != 3 {
		t.Fatalf("decode steps = %d, want 3", decodeSteps)
	}
	final, _ := s.Request("long")
	if final.GeneratedTokens != 3 || final.State != StateFinished || final.KVBlocks != 0 {
		t.Fatalf("final state = %+v", final)
	}
}

func TestDecodeWorkPrecedesPrefillInMixedBatch(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens: 6,
		MaxNumSeqs:          2,
		KVBlockCapacity:     32,
		BlockSizeTokens:     2,
		AgingInterval:       100,
	}
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	for _, req := range []Request{
		{ID: "short", PromptTokens: 4, MaxNewTokens: 4, Priority: 10},
		{ID: "long", PromptTokens: 20, MaxNewTokens: 2, Priority: 0},
	} {
		if err := s.Submit(req); err != nil {
			t.Fatal(err)
		}
	}

	seenMixed := false
	plans := runToCompletion(t, s, 50)
	for _, plan := range plans {
		if len(plan.Items) < 2 {
			continue
		}
		if plan.Items[0].Phase == PhaseDecode && plan.Items[1].Phase == PhasePrefill {
			seenMixed = true
		}
	}
	if !seenMixed {
		t.Fatal("expected at least one plan containing a decode followed by a prefill")
	}
	if s.Stats().DecodeTokens != 6 {
		t.Fatalf("decode tokens = %d, want 6", s.Stats().DecodeTokens)
	}
}

func TestPriorityAgingPreventsLowPriorityStarvation(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens:   1,
		MaxNumSeqs:            2,
		KVBlockCapacity:       64,
		BlockSizeTokens:       4,
		MaxPrefillChunkTokens: 1,
		AgingInterval:         1,
	}
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(Request{
		ID:           "high",
		PromptTokens: 50,
		MaxNewTokens: 1,
		Priority:     10,
	}); err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(Request{
		ID:           "low",
		PromptTokens: 4,
		MaxNewTokens: 1,
		Priority:     0,
	}); err != nil {
		t.Fatal(err)
	}

	firstLowIteration := int64(-1)
	for i := int64(0); i < 12; i++ {
		plan, err := s.Step()
		if err != nil {
			t.Fatal(err)
		}
		for _, item := range plan.Items {
			if item.RequestID == "low" {
				firstLowIteration = plan.Iteration
				break
			}
		}
		if firstLowIteration >= 0 {
			break
		}
	}
	if firstLowIteration < 0 {
		t.Fatal("low-priority request never received work")
	}
	if firstLowIteration > 11 {
		t.Fatalf("low-priority request first ran at iteration %d", firstLowIteration)
	}
	high, _ := s.Request("high")
	if high.State != StatePrefill || high.GeneratedTokens != 0 {
		t.Fatalf("high-priority request unexpectedly made whole-prompt status %+v", high)
	}
	low, _ := s.Request("low")
	if low.State != StatePrefill || low.PrefillOffset != 1 {
		t.Fatalf("aged low-priority request state = %+v", low)
	}

	runToCompletion(t, s, 100)
}

func TestPreemptionReleasesKVAndResumesWithRecompute(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens: 2,
		MaxNumSeqs:          2,
		KVBlockCapacity:     8,
		BlockSizeTokens:     1,
		AgingInterval:       -1,
	}
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	for _, req := range []Request{
		{ID: "a", PromptTokens: 2, MaxNewTokens: 5, Priority: 10},
		{ID: "b", PromptTokens: 2, MaxNewTokens: 5, Priority: 1},
	} {
		if err := s.Submit(req); err != nil {
			t.Fatal(err)
		}
	}

	plans := make([]StepPlan, 0)
	checker := newPlanChecker(t, cfg)
	preempted := false
	for !s.Done() {
		if len(plans) >= 50 {
			t.Fatal("scheduler did not recover after preemption")
		}
		plan, err := s.Step()
		if err != nil {
			t.Fatal(err)
		}
		checker.check(s, plan)
		plans = append(plans, plan)
		if len(plan.Preemptions) > 0 {
			preempted = true
			if plan.Preemptions[0].RequestID != "b" {
				t.Fatalf("preempted %q, want b", plan.Preemptions[0].RequestID)
			}
			b, _ := s.Request("b")
			if b.State != StateWaiting || b.KVBlocks != 0 {
				t.Fatalf("victim state after preemption = %+v", b)
			}
			if b.GeneratedTokens != 1 || b.PrefillOffset != 0 || b.ContextTokens != 3 {
				t.Fatalf("recompute state = %+v", b)
			}
			if b.Preemptions != 1 {
				t.Fatalf("preemption count = %d", b.Preemptions)
			}
		}
	}
	if !preempted {
		t.Fatal("expected a preemption")
	}

	b, _ := s.Request("b")
	if b.GeneratedTokens != 5 || b.State != StateFinished || b.Preemptions != 1 {
		t.Fatalf("recovered request final state = %+v", b)
	}
	a, _ := s.Request("a")
	if a.GeneratedTokens != 5 || a.State != StateFinished {
		t.Fatalf("priority request final state = %+v", a)
	}
	if s.Stats().Preemptions != 1 {
		t.Fatalf("total preemptions = %d, want 1", s.Stats().Preemptions)
	}
	if s.Stats().PrefillTokens != 7 {
		t.Fatalf("prefill tokens = %d, want 7 (2 initial + 2 initial + 3 recompute)", s.Stats().PrefillTokens)
	}
}

func TestPartialKVBlockProgressPreventsStall(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens:   4,
		MaxNumSeqs:            2,
		KVBlockCapacity:       2,
		BlockSizeTokens:       4,
		MaxPrefillChunkTokens: 2,
		AgingInterval:         -1,
	}
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	for _, req := range []Request{
		{ID: "a", PromptTokens: 5, MaxNewTokens: 1, Priority: 10},
		{ID: "b", PromptTokens: 4, MaxNewTokens: 1, Priority: 1},
	} {
		if err := s.Submit(req); err != nil {
			t.Fatal(err)
		}
	}

	first, err := s.Step()
	if err != nil {
		t.Fatal(err)
	}
	if first.AllocatedBlocks != 2 {
		t.Fatalf("initial blocks = %d, want 2", first.AllocatedBlocks)
	}
	second, err := s.Step()
	if err != nil {
		t.Fatal(err)
	}
	if second.UsedTokens != 4 || len(second.Items) != 2 {
		t.Fatalf("partial-block iteration did not use both sequences: %+v", second)
	}
	for _, item := range second.Items {
		if item.Phase != PhasePrefill || item.NumTokens != 2 {
			t.Fatalf("unexpected partial-block item: %+v", item)
		}
	}

	rest := runToCompletion(t, s, 20)
	if len(rest) == 0 {
		t.Fatal("expected recovery work")
	}
	fallbackSeen := false
	for _, plan := range rest {
		for _, preemption := range plan.Preemptions {
			if preemption.Reason == "prefill KV demand (liveness fallback)" {
				fallbackSeen = true
			}
		}
	}
	if !fallbackSeen {
		t.Fatal("expected a liveness-fallback preemption during the partial-block stall")
	}
	a, _ := s.Request("a")
	b, _ := s.Request("b")
	if a.State != StateFinished || b.State != StateFinished {
		t.Fatalf("requests did not finish: a=%+v b=%+v", a, b)
	}
	if s.Stats().Preemptions == 0 {
		t.Fatal("expected capacity pressure to force a preemption")
	}
}

func mixedWorkload(t *testing.T, cfg Config) (*Scheduler, []StepPlan, Snapshot) {
	t.Helper()
	s, err := New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	wantDecode := int64(0)
	for i := 0; i < 24; i++ {
		req := Request{
			ID:           "req-" + twoDigits(i),
			PromptTokens: 3 + (i*17)%50,
			MaxNewTokens: 1 + (i*7)%8,
			Priority:     i % 4,
			ArrivalStep:  int64(i / 3),
		}
		wantDecode += int64(req.MaxNewTokens)
		if err := s.Submit(req); err != nil {
			t.Fatal(err)
		}
	}
	plans := runToCompletion(t, s, 300)
	stats := s.Stats()
	if stats.DecodeTokens != wantDecode {
		t.Fatalf("decode tokens = %d, want %d", stats.DecodeTokens, wantDecode)
	}
	if stats.PrefillTokens < 24 {
		t.Fatalf("prefill throughput too low: %d tokens", stats.PrefillTokens)
	}
	if stats.Iterations >= 300 {
		t.Fatalf("mixed workload used %d iterations", stats.Iterations)
	}
	throughput := float64(stats.DecodeTokens) / float64(stats.Iterations)
	if stats.Iterations > 60 || throughput < 2.0 {
		t.Fatalf(
			"mixed workload throughput too low: %d iterations, %.2f output tokens/iteration",
			stats.Iterations,
			throughput,
		)
	}
	if stats.PeakAllocatedBlocks > cfg.KVBlockCapacity {
		t.Fatalf("peak blocks = %d, capacity = %d", stats.PeakAllocatedBlocks, cfg.KVBlockCapacity)
	}
	for _, state := range s.Requests() {
		if state.State != StateFinished || state.GeneratedTokens != state.MaxNewTokens {
			t.Fatalf("unfinished state = %+v", state)
		}
		if state.KVBlocks != 0 {
			t.Fatalf("finished request retains %d blocks", state.KVBlocks)
		}
	}
	t.Logf(
		"%d requests in %d iterations: %d decode tokens, %d prefill tokens, %.2f output tokens/iteration",
		stats.Finished,
		stats.Iterations,
		stats.DecodeTokens,
		stats.PrefillTokens,
		throughput,
	)
	return s, plans, s.Snapshot()
}

func TestDeterministicMixedWorkload(t *testing.T) {
	cfg := Config{
		MaxNumBatchedTokens:   32,
		MaxNumSeqs:            4,
		KVBlockCapacity:       128,
		BlockSizeTokens:       8,
		MaxPrefillChunkTokens: 12,
		AgingInterval:         2,
	}
	_, plansA, snapshotA := mixedWorkload(t, cfg)
	_, plansB, snapshotB := mixedWorkload(t, cfg)
	if !reflect.DeepEqual(plansA, plansB) {
		t.Fatal("identical submissions produced different step plans")
	}
	if !reflect.DeepEqual(snapshotA, snapshotB) {
		t.Fatal("identical submissions produced different final snapshots")
	}
}

func TestValidationAndLimits(t *testing.T) {
	badConfigs := []Config{
		{MaxNumBatchedTokens: 0, MaxNumSeqs: 1, KVBlockCapacity: 1},
		{MaxNumBatchedTokens: 1, MaxNumSeqs: 0, KVBlockCapacity: 1},
		{MaxNumBatchedTokens: 1, MaxNumSeqs: 1, KVBlockCapacity: 0},
		{MaxNumBatchedTokens: 1, MaxNumSeqs: 1, KVBlockCapacity: 1, BlockSizeTokens: -1},
		{MaxNumBatchedTokens: 1, MaxNumSeqs: 1, KVBlockCapacity: 1, MaxPrefillChunkTokens: -1},
		{MaxNumBatchedTokens: 1, MaxNumSeqs: 1, KVBlockCapacity: 1, PreemptionPolicy: "bad"},
	}
	for _, cfg := range badConfigs {
		if _, err := New(cfg); err == nil {
			t.Fatalf("New(%+v) succeeded, want error", cfg)
		}
	}

	s, err := New(Config{
		MaxNumBatchedTokens: 4,
		MaxNumSeqs:          2,
		KVBlockCapacity:     2,
		BlockSizeTokens:     2,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(Request{ID: "too-long", PromptTokens: 4, MaxNewTokens: 1}); err == nil {
		t.Fatal("oversized maximum context was accepted")
	}
	if err := s.Submit(Request{ID: "ok", PromptTokens: 2, MaxNewTokens: 1}); err != nil {
		t.Fatal(err)
	}
	if err := s.Submit(Request{ID: "ok", PromptTokens: 1, MaxNewTokens: 1}); err == nil {
		t.Fatal("duplicate request ID was accepted")
	}
	if err := s.Submit(Request{ID: "bad", PromptTokens: 0, MaxNewTokens: 1}); err == nil {
		t.Fatal("zero prompt was accepted")
	}
	if err := s.Submit(Request{ID: "bad", PromptTokens: 1, MaxNewTokens: 0}); err == nil {
		t.Fatal("zero output was accepted")
	}
}

func TestRunAndSnapshotHelpers(t *testing.T) {
	if _, err := New(DefaultConfig()); err != nil {
		t.Fatal(err)
	}
	empty, err := New(Config{
		MaxNumBatchedTokens: 4,
		MaxNumSeqs:          1,
		KVBlockCapacity:     4,
		BlockSizeTokens:     2,
	})
	if err != nil {
		t.Fatal(err)
	}
	plan, err := empty.Step()
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Empty() || !empty.Done() || empty.Pending() != 0 {
		t.Fatalf("unexpected empty scheduler state: plan=%+v", plan)
	}
	if _, ok := empty.Request("missing"); ok {
		t.Fatal("unknown request was found")
	}

	s, err := NewScheduler(Config{
		MaxNumBatchedTokens: 4,
		MaxNumSeqs:          2,
		KVBlockCapacity:     8,
		BlockSizeTokens:     2,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := s.AddRequest(Request{ID: "one", PromptTokens: 3, MaxNewTokens: 2}); err != nil {
		t.Fatal(err)
	}
	if s.Pending() != 1 || s.Done() {
		t.Fatal("submitted request not reflected in pending state")
	}
	if _, err := s.Run(1); err == nil {
		t.Fatal("Run did not report an exhausted iteration limit")
	}
	plans, err := s.Run(0)
	if err != nil {
		t.Fatal(err)
	}
	if len(plans) == 0 || !s.Done() {
		t.Fatalf("Run returned %d plans, done=%v", len(plans), s.Done())
	}
	if _, err := s.Run(-1); err == nil {
		t.Fatal("Run accepted a negative iteration limit")
	}
}

func TestPreemptionPolicyVictimOrdering(t *testing.T) {
	candidate := &sequence{
		request: Request{ID: "candidate", Priority: 10},
		seqNo:   0,
		state:   StateDecode,
		blocks:  1,
	}
	lowOld := &sequence{
		request: Request{ID: "low-old", Priority: 1},
		seqNo:   1,
		state:   StateDecode,
		blocks:  1,
	}
	midNew := &sequence{
		request: Request{ID: "mid-new", Priority: 5},
		seqNo:   3,
		state:   StateDecode,
		blocks:  1,
	}

	lowest, err := New(Config{
		MaxNumBatchedTokens: 8,
		MaxNumSeqs:          3,
		KVBlockCapacity:     8,
		BlockSizeTokens:     1,
		PreemptionPolicy:    PreemptLowestPriorityThenNewest,
	})
	if err != nil {
		t.Fatal(err)
	}
	lowest.seqs = []*sequence{candidate, lowOld, midNew}
	if got := lowest.chooseVictim(candidate, nil); got != lowOld {
		t.Fatalf("lowest-priority policy chose %v, want low-old", got)
	}

	newest, err := New(Config{
		MaxNumBatchedTokens: 8,
		MaxNumSeqs:          3,
		KVBlockCapacity:     8,
		BlockSizeTokens:     1,
		PreemptionPolicy:    PreemptNewest,
	})
	if err != nil {
		t.Fatal(err)
	}
	newest.seqs = []*sequence{candidate, lowOld, midNew}
	if got := newest.chooseVictim(candidate, nil); got != midNew {
		t.Fatalf("newest policy chose %v, want mid-new", got)
	}

	prefillCandidate := &sequence{
		request: Request{ID: "prefill", Priority: 10},
		seqNo:   0,
		state:   StatePrefill,
		blocks:  1,
	}
	decodeVictim := &sequence{
		request: Request{ID: "decode", Priority: 1},
		seqNo:   1,
		state:   StateDecode,
		blocks:  1,
	}
	protected, err := New(Config{
		MaxNumBatchedTokens: 8,
		MaxNumSeqs:          2,
		KVBlockCapacity:     8,
		BlockSizeTokens:     1,
	})
	if err != nil {
		t.Fatal(err)
	}
	protected.seqs = []*sequence{prefillCandidate, decodeVictim}
	if got := protected.chooseVictim(prefillCandidate, nil); got != nil {
		t.Fatalf("default policy evicted a decode for prefill: %v", got)
	}

	unprotected, err := New(Config{
		MaxNumBatchedTokens:      8,
		MaxNumSeqs:               2,
		KVBlockCapacity:          8,
		BlockSizeTokens:          1,
		PreemptDecodesForPrefill: true,
	})
	if err != nil {
		t.Fatal(err)
	}
	unprotected.seqs = []*sequence{prefillCandidate, decodeVictim}
	if got := unprotected.chooseVictim(prefillCandidate, nil); got != decodeVictim {
		t.Fatalf("configured prefill eviction chose %v, want decode", got)
	}
}

func TestRandomizedHardInvariantsAndConvergence(t *testing.T) {
	for scenario := 0; scenario < 500; scenario++ {
		scenario := scenario
		t.Run(fmt.Sprintf("scenario-%02d", scenario), func(t *testing.T) {
			rng := rand.New(rand.NewSource(int64(10_000 + scenario)))
			blockSize := 1 + rng.Intn(8)
			capacityBlocks := 2 + rng.Intn(20)
			capacityTokens := blockSize * capacityBlocks
			policy := PreemptLowestPriorityThenNewest
			if scenario%2 == 1 {
				policy = PreemptNewest
			}
			aging := int64(-1)
			if scenario%3 != 0 {
				aging = int64(1 + rng.Intn(6))
			}
			cfg := Config{
				MaxNumBatchedTokens:   1 + rng.Intn(16),
				MaxNumSeqs:            1 + rng.Intn(5),
				KVBlockCapacity:       capacityBlocks,
				BlockSizeTokens:       blockSize,
				MaxPrefillChunkTokens: rng.Intn(7),
				AgingInterval:         aging,
				PreemptionPolicy:      policy,
			}
			s, err := New(cfg)
			if err != nil {
				t.Fatal(err)
			}

			requestCount := 5 + rng.Intn(12)
			for i := 0; i < requestCount; i++ {
				prompt := 1 + rng.Intn(capacityTokens-1)
				maxNew := 1 + rng.Intn(minInt(6, capacityTokens-prompt))
				req := Request{
					ID:           fmt.Sprintf("r%02d", i),
					PromptTokens: prompt,
					MaxNewTokens: maxNew,
					Priority:     rng.Intn(9) - 3,
					ArrivalStep:  int64(i / 3),
				}
				if err := s.Submit(req); err != nil {
					t.Fatal(err)
				}
			}

			checker := newPlanChecker(t, cfg)
			iterations := 0
			for !s.Done() {
				if iterations >= 20_000 {
					t.Fatalf("no convergence after %d iterations: %+v", iterations, s.Snapshot())
				}
				plan, err := s.Step()
				if err != nil {
					t.Fatalf("iteration %d: %v", iterations, err)
				}
				checker.check(s, plan)
				iterations++
			}
			if s.Stats().Finished != int64(requestCount) {
				t.Fatalf("finished %d of %d", s.Stats().Finished, requestCount)
			}
			for _, state := range s.Requests() {
				if state.GeneratedTokens != state.MaxNewTokens {
					t.Fatalf("request %q generated %d of %d", state.ID, state.GeneratedTokens, state.MaxNewTokens)
				}
			}
		})
	}
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

func twoDigits(n int) string {
	if n < 10 {
		return "0" + string(rune('0'+n))
	}
	return string([]byte{byte('0' + n/10), byte('0' + n%10)})
}
