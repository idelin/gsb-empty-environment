package zero3

import (
	"math"
	"testing"
)

func opsFor(r *Result, kind OpKind, param int) []Op {
	var out []Op
	for _, op := range r.Ops {
		if op.Kind == kind && (param < 0 || op.Param == param) {
			out = append(out, op)
		}
	}
	return out
}

func layerOp(r *Result, kind OpKind, micro, layer int) Op {
	for _, op := range r.Ops {
		if op.Kind == kind && op.Micro == micro && op.Layer == layer {
			return op
		}
	}
	return Op{ID: -1}
}

func maxGrads(r *Result) int64 {
	var m int64
	for _, s := range r.Samples {
		if s.Grads > m {
			m = s.Grads
		}
	}
	return m
}

func sampleAt(r *Result, t float64) MemSample {
	var last MemSample
	for _, s := range r.Samples {
		if s.Time <= t+eps {
			last = s
		}
	}
	return last
}

// tiedModel: input embedding (E) shared with the LM head of the last layer.
func tiedModel() Model {
	return Model{
		Params: []Param{
			{ID: 0, Name: "embed+lmhead", Bytes: 8000},
			{ID: 1, Name: "p1", Bytes: 2000},
			{ID: 2, Name: "p2", Bytes: 2000},
		},
		Layers: []Layer{
			{Name: "embed", ParamIDs: []int{0, 1}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "block", ParamIDs: []int{2}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "lmhead", ParamIDs: []int{0}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
		},
	}
}

// Acceptance 1: tied embedding/LM-head weights spanning first and last layers
// must not be released early; the full parameter stays resident across the
// whole forward pass and is gathered exactly once per phase.
func TestTiedWeightsRefCountNoEarlyRelease(t *testing.T) {
	r := Simulate(tiedModel(), Config{
		DP: 2, MicroBatches: 1, PrefetchLimit: 2, Bandwidth: 1e12,
	})
	if err := r.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	gathers := opsFor(r, OpAllGather, 0)
	if len(gathers) != 2 {
		t.Fatalf("tied param gathered %d times, want 2 (one per phase)", len(gathers))
	}
	releases := opsFor(r, OpRelease, 0)
	if len(releases) != 2 {
		t.Fatalf("tied param released %d times, want 2", len(releases))
	}
	fwdEmbed := layerOp(r, OpForward, 0, 0)
	fwdHead := layerOp(r, OpForward, 0, 2)
	if releases[0].Start < fwdHead.End-eps {
		t.Fatalf("tied param released at %v before last forward use ends at %v",
			releases[0].Start, fwdHead.End)
	}
	// Between the first and last forward uses the full param must stay live.
	mid := sampleAt(r, (fwdEmbed.End+fwdHead.Start)/2)
	if mid.FullParams < 8000 {
		t.Fatalf("full tied param not resident mid-forward: FullParams=%d", mid.FullParams)
	}
	// Backward: gathered once, released only after the first layer's backward.
	bwdEmbed := layerOp(r, OpBackward, 0, 0)
	if releases[1].Start < bwdEmbed.End-eps {
		t.Fatalf("tied param released in backward at %v before last use ends at %v",
			releases[1].Start, bwdEmbed.End)
	}
}

// Acceptance 2: a checkpointed layer triggers a second AllGather in backward
// and recomputes locally before producing gradients.
func TestCheckpointBackwardRecomputeSecondGather(t *testing.T) {
	m := Model{
		Params: []Param{
			{ID: 0, Name: "p0", Bytes: 2000},
			{ID: 1, Name: "p1", Bytes: 2000},
			{ID: 2, Name: "p2", Bytes: 2000},
		},
		Layers: []Layer{
			{Name: "l0", ParamIDs: []int{0}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "l1", ParamIDs: []int{1}, FwdTime: 10, BwdTime: 10, ActBytes: 100, Checkpoint: true},
			{Name: "l2", ParamIDs: []int{2}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
		},
	}
	r := Simulate(m, Config{DP: 2, MicroBatches: 1, PrefetchLimit: 2, Bandwidth: 1e12})
	if err := r.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	gathers := opsFor(r, OpAllGather, 1)
	if len(gathers) != 2 {
		t.Fatalf("checkpointed param gathered %d times, want 2 (fwd + bwd recompute)", len(gathers))
	}
	rc := layerOp(r, OpRecompute, 0, 1)
	if rc.ID < 0 {
		t.Fatal("no Recompute op for checkpointed layer")
	}
	bwd := layerOp(r, OpBackward, 0, 1)
	if rc.Start < gathers[1].End-eps {
		t.Fatalf("recompute starts at %v before second gather completes at %v", rc.Start, gathers[1].End)
	}
	if bwd.Start < rc.End-eps {
		t.Fatalf("backward starts at %v before recompute completes at %v", bwd.Start, rc.End)
	}
	// The checkpointed activation must not be stored during forward: at the
	// end of the forward pass only l0 and l2 activations are live.
	fwdL2 := layerOp(r, OpForward, 0, 2)
	if s := sampleAt(r, fwdL2.End); s.Activations != 200 {
		t.Fatalf("activations after forward = %d, want 200 (checkpoint not stored)", s.Activations)
	}
}

// Acceptance 3: no_sync accumulates full gradients locally for the first M-1
// micro-batches and only reduce-scatters on the last one, producing the
// characteristic peak-memory jump.
func TestNoSyncMicroBatchesPeakJump(t *testing.T) {
	m := Model{
		Params: []Param{
			{ID: 0, Name: "p0", Bytes: 4000},
			{ID: 1, Name: "p1", Bytes: 4000},
		},
		Layers: []Layer{
			{Name: "l0", ParamIDs: []int{0}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "l1", ParamIDs: []int{1}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
		},
	}
	base := Config{DP: 4, MicroBatches: 3, PrefetchLimit: 1, Bandwidth: 1e12}

	cfgNS := base
	cfgNS.NoSync = true
	rNS := Simulate(m, cfgNS)
	if err := rNS.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	rs := opsFor(rNS, OpReduceScatter, -1)
	if len(rs) != 2 {
		t.Fatalf("no_sync: %d ReduceScatters, want 2 (one per param, last micro-batch)", len(rs))
	}
	for _, op := range rs {
		if op.Micro != 2 {
			t.Fatalf("no_sync: ReduceScatter fired on micro-batch %d, want last (2)", op.Micro)
		}
	}
	if got := maxGrads(rNS); got != 8000 {
		t.Fatalf("no_sync peak grad buffers = %d, want 8000 (full accumulation)", got)
	}

	cfgSync := base
	rSync := Simulate(m, cfgSync)
	// Sync mode: one transient full gradient (4000) coexists with the two
	// persistent 1/DP shards (1000 each) before its ReduceScatter completes.
	if got := maxGrads(rSync); got != 6000 {
		t.Fatalf("sync peak grad buffers = %d, want 6000 (transient + shards)", got)
	}
	if maxGrads(rNS) <= maxGrads(rSync) {
		t.Fatalf("expected no_sync peak (%d) to exceed sync peak (%d)",
			maxGrads(rNS), maxGrads(rSync))
	}
}

// Acceptance 4: a tight memBudget forces prefetch degradation while the
// simulated peak stays within budget (no OOM).
func TestMemBudgetThrottlesPrefetchNoOOM(t *testing.T) {
	m := Model{
		Params: []Param{
			{ID: 0, Name: "p0", Bytes: 1000},
			{ID: 1, Name: "p1", Bytes: 1000},
			{ID: 2, Name: "p2", Bytes: 1000},
			{ID: 3, Name: "p3", Bytes: 1000},
		},
		Layers: []Layer{
			{Name: "l0", ParamIDs: []int{0}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "l1", ParamIDs: []int{1}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "l2", ParamIDs: []int{2}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
			{Name: "l3", ParamIDs: []int{3}, FwdTime: 10, BwdTime: 10, ActBytes: 100},
		},
	}
	base := Config{DP: 2, MicroBatches: 1, PrefetchLimit: 3, Bandwidth: 1e12}

	unlimited := Simulate(m, base)
	if err := unlimited.Validate(); err != nil {
		t.Fatalf("Validate unlimited: %v", err)
	}
	if unlimited.PrefetchDegraded != 0 {
		t.Fatalf("unlimited budget degraded prefetch %d times", unlimited.PrefetchDegraded)
	}

	cfg := base
	cfg.MemBudget = 5000
	throttled := Simulate(m, cfg)
	if err := throttled.Validate(); err != nil {
		t.Fatalf("Validate throttled: %v", err)
	}
	if throttled.OOM {
		t.Fatalf("unexpected OOM: %v", throttled.Violations)
	}
	if throttled.PrefetchDegraded == 0 {
		t.Fatal("tight budget did not degrade any prefetch")
	}
	if throttled.Peak.Total > cfg.MemBudget {
		t.Fatalf("peak %d exceeds budget %d", throttled.Peak.Total, cfg.MemBudget)
	}
	if throttled.Peak.Total >= unlimited.Peak.Total {
		t.Fatalf("throttled peak %d not below unlimited peak %d",
			throttled.Peak.Total, unlimited.Peak.Total)
	}
	t.Logf("unlimited peak=%d throttled peak=%d degraded=%d",
		unlimited.Peak.Total, throttled.Peak.Total, throttled.PrefetchDegraded)
}

// Acceptance 5: a larger mixed model (tied weights + checkpoints + no_sync +
// multiple micro-batches) yields an acyclic, race-free event graph and a
// consistent peak breakdown.
func TestTimelineAcyclicNoDataRace(t *testing.T) {
	m := Model{
		Params: []Param{
			{ID: 0, Name: "tied", Bytes: 6000},
			{ID: 1, Name: "p1", Bytes: 1500},
			{ID: 2, Name: "p2", Bytes: 1500},
			{ID: 3, Name: "p3", Bytes: 1500},
			{ID: 4, Name: "p4", Bytes: 1500},
		},
		Layers: []Layer{
			{Name: "embed", ParamIDs: []int{0, 1}, FwdTime: 8, BwdTime: 9, ActBytes: 120},
			{Name: "b1", ParamIDs: []int{2}, FwdTime: 6, BwdTime: 7, ActBytes: 200, Checkpoint: true},
			{Name: "b2", ParamIDs: []int{3}, FwdTime: 6, BwdTime: 7, ActBytes: 200},
			{Name: "b3", ParamIDs: []int{4}, FwdTime: 6, BwdTime: 7, ActBytes: 200, Checkpoint: true},
			{Name: "head", ParamIDs: []int{0}, FwdTime: 8, BwdTime: 9, ActBytes: 120},
		},
	}
	r := Simulate(m, Config{
		DP: 4, MicroBatches: 2, NoSync: true, PrefetchLimit: 2, Bandwidth: 1e11,
	})
	if err := r.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	if r.TotalTime <= 0 {
		t.Fatal("non-positive total step time")
	}
	// Total time must cover the critical path of every op.
	for _, op := range r.Ops {
		if op.End > r.TotalTime+eps {
			t.Fatalf("op %d ends after reported total time", op.ID)
		}
		if op.End < op.Start-eps || math.IsNaN(op.End) {
			t.Fatalf("op %d has invalid interval [%v,%v]", op.ID, op.Start, op.End)
		}
	}
	// Peak breakdown must be self-consistent.
	p := r.Peak
	if p.Total != p.ParamShards+p.FullParams+p.Grads+p.Activations {
		t.Fatalf("peak breakdown inconsistent: %+v", p)
	}
	var wantShards int64
	for _, prm := range m.Params {
		wantShards += prm.Bytes / 4
	}
	if p.ParamShards != wantShards {
		t.Fatalf("persistent shards at peak = %d, want %d", p.ParamShards, wantShards)
	}
	// no_sync with M=2: every ReduceScatter belongs to the last micro-batch.
	for _, op := range opsFor(r, OpReduceScatter, -1) {
		if op.Micro != 1 {
			t.Fatalf("ReduceScatter on micro-batch %d, want 1", op.Micro)
		}
	}
}

// Every gathered parameter must be released exactly once per gather, and the
// full-parameter component must return to zero between phases.
func TestFullParamReturnsToShardBetweenPhases(t *testing.T) {
	r := Simulate(tiedModel(), Config{
		DP: 2, MicroBatches: 2, PrefetchLimit: 2, Bandwidth: 1e12,
	})
	if err := r.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	lastFwd := layerOp(r, OpForward, 0, 2)
	s := sampleAt(r, lastFwd.End)
	if s.FullParams != 0 {
		t.Fatalf("full params = %d after forward pass, want 0 (all resharded)", s.FullParams)
	}
	final := r.Samples[len(r.Samples)-1]
	if final.FullParams != 0 || final.Activations != 0 {
		t.Fatalf("residual memory at step end: %+v", final)
	}
}
