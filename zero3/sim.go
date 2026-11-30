package zero3

// Simulator incrementally builds the execution timeline for one optimizer
// step while tracking committed memory usage for budget decisions.
type Simulator struct {
	cfg   Config
	model Model

	ops   []Op
	commT float64 // communication stream availability time
	compT float64 // compute stream availability time

	// committed memory view (bytes), used for prefetch budget decisions
	shards int64
	full   int64
	grads  int64
	acts   int64

	deltas []memDelta // timestamped memory mutations for the exact peak sweep

	uses     []int // number of layers referencing each parameter
	fwdLeft  []int // forward-phase references not yet released
	bwdLeft  []int // backward-phase references not yet released
	gradLeft []int // gradient contributions not yet produced this step

	materialized []bool // full parameter currently resident (or committed)
	inflight     []bool // AllGather issued by the prefetcher, not yet consumed
	availOp      []int  // op ID whose RecordEvent marks the full parameter ready
	accumBuf     []bool // no_sync full-gradient accumulation buffer allocated
	gradShard    []bool // persistent 1/DP gradient shard buffer allocated

	inflightCount int
	degraded      int // number of prefetch attempts throttled by memBudget
	violations    []string
}

// Simulate runs the full optimizer step and returns the execution plan.
func Simulate(m Model, cfg Config) *Result {
	if cfg.DP < 1 {
		cfg.DP = 1
	}
	if cfg.MicroBatches < 1 {
		cfg.MicroBatches = 1
	}
	if cfg.Bandwidth <= 0 {
		cfg.Bandwidth = 1
	}
	n := len(m.Params)
	s := &Simulator{
		cfg:          cfg,
		model:        m,
		uses:         make([]int, n),
		fwdLeft:      make([]int, n),
		bwdLeft:      make([]int, n),
		gradLeft:     make([]int, n),
		materialized: make([]bool, n),
		inflight:     make([]bool, n),
		availOp:      make([]int, n),
		accumBuf:     make([]bool, n),
		gradShard:    make([]bool, n),
	}
	for i := range s.availOp {
		s.availOp[i] = -1
	}
	for _, l := range m.Layers {
		for _, p := range l.ParamIDs {
			s.uses[p]++
		}
	}
	for _, p := range m.Params {
		s.shards += cfg.ShardBytes(p)
	}
	// Persistent 1/DP parameter shards are resident for the whole step.
	s.deltas = append(s.deltas, memDelta{t: 0, comp: cShard, amt: s.shards})

	for mb := 0; mb < cfg.MicroBatches; mb++ {
		s.resetCounts()
		s.forward(mb)
		s.backward(mb)
	}
	return s.finish()
}

func (s *Simulator) resetCounts() {
	for p := range s.model.Params {
		s.fwdLeft[p] = s.uses[p]
		s.bwdLeft[p] = s.uses[p]
		s.gradLeft[p] = s.uses[p]
	}
}

func (s *Simulator) newOp(kind OpKind, stream Stream, micro, layer, param int,
	start, end float64, waits []int, note string) int {
	id := len(s.ops)
	s.ops = append(s.ops, Op{
		ID: id, Kind: kind, Stream: stream, Micro: micro, Layer: layer,
		Param: param, Start: start, End: end, Waits: waits, Note: note,
	})
	return id
}

// gather issues an AllGather on the communication stream and commits the
// full-parameter memory. The gather cannot start before the scheduler's
// current time horizon (compT), keeping comm-stream timestamps causal with
// already-scheduled compute ops.
func (s *Simulator) gather(p, mb, layer int) int {
	sz := s.model.Params[p].Bytes
	start := maxf(s.commT, s.compT)
	end := start + s.cfg.collectiveTime(sz)
	op := s.newOp(OpAllGather, CommStream, mb, layer, p, start, end, nil, "")
	s.commT = end
	s.availOp[p] = op
	s.full += sz
	s.deltas = append(s.deltas, memDelta{t: end, comp: cFull, amt: sz})
	return op
}

// release drops the full parameter back to its persistent 1/DP shard. It is
// only invoked once the phase-local reference count reached zero, i.e. every
// ready compute task and every active phase of sharing layers released the
// parameter.
func (s *Simulator) release(p, afterOp int, t float64, mb int) {
	sz := s.model.Params[p].Bytes
	s.newOp(OpRelease, ComputeStream, mb, -1, p, t, t, []int{afterOp}, "reshard to 1/DP")
	s.materialized[p] = false
	s.full -= sz
	s.deltas = append(s.deltas, memDelta{t: t, comp: cFull, amt: -sz})
}

// ensureParams makes every parameter of the layer resident, consuming
// in-flight prefetches or issuing just-in-time gathers, and returns the
// WaitEvent dependencies for the consuming compute op.
func (s *Simulator) ensureParams(layerIdx, mb int) []int {
	var waits []int
	for _, p := range s.model.Layers[layerIdx].ParamIDs {
		switch {
		case s.materialized[p]:
			waits = append(waits, s.availOp[p])
		case s.inflight[p]:
			s.inflight[p] = false
			s.inflightCount--
			s.materialized[p] = true
			waits = append(waits, s.availOp[p])
		default:
			if !s.budgetOK(s.model.Params[p].Bytes, 0) {
				s.violations = append(s.violations,
					"just-in-time gather exceeds memBudget")
			}
			s.materialized[p] = true
			waits = append(waits, s.gather(p, mb, layerIdx))
		}
	}
	return waits
}

// budgetOK reports whether adding `add` bytes (plus a conservative reserve
// for known future allocations in the current phase) stays within memBudget.
func (s *Simulator) budgetOK(add, reserve int64) bool {
	if s.cfg.MemBudget <= 0 {
		return true
	}
	return s.shards+s.full+s.grads+s.acts+add+reserve <= s.cfg.MemBudget
}

// reserve estimates memory that the remainder of the current phase will
// unavoidably allocate, so prefetch decisions never strand the budget.
func (s *Simulator) reserve(fromLayer int, fwd bool) int64 {
	if fwd {
		var r int64
		for j := fromLayer; j < len(s.model.Layers); j++ {
			if !s.model.Layers[j].Checkpoint {
				r += s.model.Layers[j].ActBytes
			}
		}
		return r
	}
	var r int64
	for p := range s.model.Params {
		if s.gradLeft[p] == 0 {
			continue
		}
		// Sync mode: transient full gradients until each ReduceScatter.
		// no_sync: persistent accumulation buffers until the last micro-batch.
		if !s.cfg.NoSync || !s.accumBuf[p] {
			r += s.model.Params[p].Bytes
		}
	}
	return r
}

// tryPrefetch issues AllGathers for upcoming layers while the prefetch limit
// and the memory budget allow; otherwise the prefetch depth is degraded.
func (s *Simulator) tryPrefetch(mb, fromLayer, step int, fwd bool) {
	if s.cfg.PrefetchLimit <= 0 {
		return
	}
	n := len(s.model.Layers)
	reserve := s.reserve(fromLayer, fwd)
	for j := fromLayer; j >= 0 && j < n; j += step {
		for _, p := range s.model.Layers[j].ParamIDs {
			if s.materialized[p] || s.inflight[p] {
				continue
			}
			if s.inflightCount >= s.cfg.PrefetchLimit {
				return
			}
			sz := s.model.Params[p].Bytes
			if !s.budgetOK(sz, reserve) {
				s.degraded++
				continue
			}
			s.gather(p, mb, j)
			s.inflight[p] = true
			s.inflightCount++
		}
	}
}

func (s *Simulator) addActs(amt int64, t float64) {
	s.acts += amt
	s.deltas = append(s.deltas, memDelta{t: t, comp: cAct, amt: amt})
}

func (s *Simulator) addGrads(amt int64, t float64) {
	s.grads += amt
	s.deltas = append(s.deltas, memDelta{t: t, comp: cGrad, amt: amt})
}

func maxf(a, b float64) float64 {
	if a > b {
		return a
	}
	return b
}

func (s *Simulator) depEnd(waits []int) float64 {
	t := s.compT
	for _, w := range waits {
		t = maxf(t, s.ops[w].End)
	}
	return t
}

func (s *Simulator) forward(mb int) {
	for i := range s.model.Layers {
		l := &s.model.Layers[i]
		waits := s.ensureParams(i, mb)
		start := s.depEnd(waits)
		op := s.newOp(OpForward, ComputeStream, mb, i, -1, start, start+l.FwdTime, waits, "")
		s.ops[op].Params = append([]int(nil), l.ParamIDs...)
		s.compT = start + l.FwdTime
		if l.ActBytes > 0 && !l.Checkpoint {
			s.addActs(l.ActBytes, s.compT)
		}
		for _, p := range l.ParamIDs {
			s.fwdLeft[p]--
			if s.fwdLeft[p] == 0 {
				s.release(p, op, s.compT, mb)
			}
		}
		s.tryPrefetch(mb, i+1, 1, true)
	}
}

func (s *Simulator) backward(mb int) {
	last := !s.cfg.NoSync || mb == s.cfg.MicroBatches-1
	for i := len(s.model.Layers) - 1; i >= 0; i-- {
		l := &s.model.Layers[i]
		waits := s.ensureParams(i, mb)
		depEnd := s.depEnd(waits)
		if l.Checkpoint {
			// Recompute the checkpointed layer locally before its backward:
			// the full parameters were re-gathered above for exactly this.
			rc := s.newOp(OpRecompute, ComputeStream, mb, i, -1, depEnd, depEnd+l.FwdTime, waits, "checkpoint recompute")
			s.ops[rc].Params = append([]int(nil), l.ParamIDs...)
			s.compT = depEnd + l.FwdTime
			if l.ActBytes > 0 {
				s.addActs(l.ActBytes, s.compT)
			}
			depEnd = s.compT
			waits = []int{rc}
		}
		bwd := s.newOp(OpBackward, ComputeStream, mb, i, -1, depEnd, depEnd+l.BwdTime, waits, "")
		s.ops[bwd].Params = append([]int(nil), l.ParamIDs...)
		s.compT = depEnd + l.BwdTime
		if l.ActBytes > 0 {
			s.addActs(-l.ActBytes, s.compT)
		}
		for _, p := range l.ParamIDs {
			s.bwdLeft[p]--
			if s.bwdLeft[p] == 0 {
				s.release(p, bwd, s.compT, mb)
			}
			s.gradLeft[p]--
			if s.gradLeft[p] == 0 {
				s.scatterGrad(p, mb, bwd, last)
			}
		}
		s.tryPrefetch(mb, i-1, -1, false)
	}
}

// scatterGrad handles gradient memory once every contribution to a
// parameter's gradient has been produced in this step.
func (s *Simulator) scatterGrad(p, mb, bwdOp int, last bool) {
	sz := s.model.Params[p].Bytes
	if s.cfg.NoSync && !last {
		// no_sync: accumulate full gradients locally, no ReduceScatter.
		if !s.accumBuf[p] {
			s.accumBuf[p] = true
			s.addGrads(sz, s.compT)
		}
		return
	}
	if !s.cfg.NoSync {
		// Transient full gradient buffer until the ReduceScatter completes.
		s.addGrads(sz, s.compT)
	}
	start := maxf(s.commT, s.ops[bwdOp].End)
	end := start + s.cfg.collectiveTime(sz)
	s.newOp(OpReduceScatter, CommStream, mb, -1, p, start, end, []int{bwdOp}, "")
	s.commT = end
	// The full buffer (transient or accumulation) collapses; the persistent
	// 1/DP gradient shard is allocated once and reused across micro-batches.
	s.accumBuf[p] = false
	delta := -sz
	if !s.gradShard[p] {
		s.gradShard[p] = true
		delta += s.cfg.ShardBytes(s.model.Params[p])
	}
	s.addGrads(delta, end)
}

func (s *Simulator) finish() *Result {
	total := 0.0
	for _, op := range s.ops {
		total = maxf(total, op.End)
	}
	peak, samples := sweep(s.deltas)
	return &Result{
		Ops:              s.ops,
		TotalTime:        total,
		Peak:             peak,
		Samples:          samples,
		PrefetchDegraded: s.degraded,
		OOM:              len(s.violations) > 0,
		Violations:       s.violations,
	}
}
