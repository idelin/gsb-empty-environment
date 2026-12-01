package pipeline

import (
	"fmt"
)

// computeOp is a local compute action without communication rendezvous.
type computeOp struct {
	kind ActionKind
	mb   int
	v    int
}

// ownerRank returns the physical rank that owns global virtual stage g.
//
// Megatron-style strided assignment is used: global stage g = v*P + r is
// owned by rank r (its v-th model chunk). A micro-batch therefore visits
// ranks in the repeating order 0,1,...,P-1,0,1,... as it crosses the V*P
// global stages, and every stage boundary is a rank-to-rank rendezvous
// (including the P-1 -> 0 wrap between consecutive chunks).
func ownerRank(g, p int) int { return g % p }

// buildComputeSchedules produces the ordered compute actions of every rank and
// the authoritative discrete time step assigned to each action.
func buildComputeSchedules(cfg Config) ([][]computeOp, [][]int, []int, error) {
	switch cfg.Strategy {
	case GPipe:
		compute := buildGPipe(cfg)
		return compute, gpipeTimes(cfg, compute), gpipeBound(cfg), nil
	case OneF1B:
		bound := oneF1BBound(cfg)
		compute, times := build1F1BSchedule(cfg, bound)
		return compute, times, bound, nil
	case Interleaved1F1B:
		bound := interleavedBound(cfg)
		compute, times := build1F1BSchedule(cfg, bound)
		return compute, times, bound, nil
	default:
		return nil, nil, nil, fmt.Errorf("pipeline: unsupported strategy %s", cfg.Strategy)
	}
}

// buildGPipe emits all forwards followed by all backwards on every rank.
// gpipeTimes assigns discrete time steps to a GPipe compute schedule using the
// same strict dependency timing as the 1F1B event builder: each rank performs
// at most one compute action per step and cross-rank outputs arrive one step
// later.
func gpipeTimes(cfg Config, compute [][]computeOp) [][]int {
	p, stages := cfg.Stages, cfg.GlobalStages()
	fTime := make([]map[int]int, stages)
	bTime := make([]map[int]int, stages)
	for g := range fTime {
		fTime[g] = make(map[int]int)
		bTime[g] = make(map[int]int)
	}
	pc := make([]int, p)
	timeNow := make([]int, p)
	times := make([][]int, p)
	total := 2 * cfg.VirtualStages * cfg.MicroBatches

	for remaining := p * total; remaining > 0; {
		fSnap, bSnap := snapshotTimes(fTime), snapshotTimes(bTime)
		progress := false
		for r := 0; r < p; r++ {
			if pc[r] >= total {
				continue
			}
			op := compute[r][pc[r]]
			g := r + op.v*p
			// Same-rank completions are immediately visible (one ordered
			// stream); cross-rank completions use the round snapshot.
			eligible := true
			if op.kind == Forward && g > 0 {
				dep := fSnap[g-1][op.mb]
				if ownerRank(g-1, p) == r {
					dep = fTime[g-1][op.mb]
				}
				eligible = dep != 0
			}
			if op.kind == Backward {
				if fTime[g][op.mb] == 0 {
					eligible = false
				} else if g < stages-1 {
					deeper := bSnap[g+1][op.mb]
					if ownerRank(g+1, p) == r {
						deeper = bTime[g+1][op.mb]
					}
					eligible = deeper != 0
				}
			}
			timeNow[r]++
			if !eligible {
				continue
			}
			times[r] = append(times[r], timeNow[r])
			if op.kind == Forward {
				fTime[g][op.mb] = timeNow[r]
			} else {
				bTime[g][op.mb] = timeNow[r]
			}
			pc[r]++
			remaining--
			progress = true
		}
		if !progress {
			panic("pipeline: GPipe timing stalled")
		}
	}
	return times
}

func buildGPipe(cfg Config) [][]computeOp {
	p, m, vv := cfg.Stages, cfg.MicroBatches, cfg.VirtualStages
	out := make([][]computeOp, p)
	for r := 0; r < p; r++ {
		ops := make([]computeOp, 0, 2*m*vv)
		for mb := 0; mb < m; mb++ {
			for v := 0; v < vv; v++ {
				ops = append(ops, computeOp{Forward, mb, v})
			}
		}
		for mb := m - 1; mb >= 0; mb-- {
			for v := vv - 1; v >= 0; v-- {
				ops = append(ops, computeOp{Backward, mb, v})
			}
		}
		out[r] = ops
	}
	return out
}

// scheduledOp is a compute action placed at a global discrete time.
type scheduledOp struct {
	time int
	rank int
	op   computeOp
}

// rankScheduler tracks one rank inside the time-stepped construction.
type rankScheduler struct {
	time     int
	nextF    int
	inflight map[mbChunk]struct{}
	backed   map[mbChunk]struct{}
	ops      []computeOp
	opTime   []int
}

// build1F1BSchedule constructs both standard and interleaved 1F1B schedules
// with a time-stepped discrete-event pass.
//
// At each global step every rank executes at most one compute action. A
// forward is eligible when its shallower-stage forward finished at a strictly
// earlier step; a backward is eligible when both its own forward and the
// deeper-stage backward finished at strictly earlier steps. Ranks fill their
// warmup up to the structural in-flight bound, then prefer an eligible
// backward (the one-forward-one-backward steady state) and finally take any
// eligible forward. Materializing each rank's actions in global time order
// yields the exact local plan; strict-step dependencies guarantee the plan is
// executable under blocking rendezvous without circular waits.
func build1F1BSchedule(cfg Config, bound []int) ([][]computeOp, [][]int) {
	p, m, stages := cfg.Stages, cfg.MicroBatches, cfg.GlobalStages()

	fTime := make([]map[int]int, stages)
	bTime := make([]map[int]int, stages)
	for g := 0; g < stages; g++ {
		fTime[g] = make(map[int]int)
		bTime[g] = make(map[int]int)
	}
	sched := make([]rankScheduler, p)
	for r := range sched {
		sched[r].inflight = make(map[mbChunk]struct{})
		sched[r].backed = make(map[mbChunk]struct{})
	}

	total := 2 * cfg.VirtualStages * m
	remaining := p * total
	for now := 1; remaining > 0; now++ {
		progress := false
		// Snapshot at the step boundary: actions placed by any rank during this
		// step are invisible to the other ranks until the next step, matching
		// blocking rendezvous semantics (no same-step circular dependency).
		fSnap := snapshotTimes(fTime)
		bSnap := snapshotTimes(bTime)
		for r := 0; r < p; r++ {
			rs := &sched[r]
			if len(rs.ops) >= total {
				continue
			}

			// Warmup: fill in-flight activations up to the structural bound.
			// Steady/cooldown: drain an eligible backward first, otherwise
			// keep the pipeline fed with the next eligible forward.
			if len(rs.inflight) < bound[r] {
				if op, mb, v, ok := chooseForward(cfg, r, rs, fSnap, now, bound[r]); ok {
					place(cfg, r, rs, op, mb, v, now, fTime)
					remaining--
					progress = true
					continue
				}
			}
			if op, mb, v, ok := chooseBackward(cfg, r, rs, fSnap, bSnap, now); ok {
				place(cfg, r, rs, op, mb, v, now, bTime)
				remaining--
				progress = true
				continue
			}
			if op, mb, v, ok := chooseForward(cfg, r, rs, fSnap, now, bound[r]); ok {
				place(cfg, r, rs, op, mb, v, now, fTime)
				remaining--
				progress = true
			}
		}
		if !progress {
			panic("pipeline: 1F1B scheduler stalled (no eligible action while work remains)")
		}
	}

	out := make([][]computeOp, p)
	times := make([][]int, p)
	for r := range sched {
		out[r] = sched[r].ops
		times[r] = sched[r].opTime
	}
	return out, times
}

// chooseForward returns the next eligible forward within the in-flight bound.
// Warmup priority is enforced by the caller through chooseBackward gating.
func chooseForward(cfg Config, r int, rs *rankScheduler, fTime []map[int]int, now, maxInFlight int) (computeOp, int, int, bool) {
	if len(rs.inflight) >= maxInFlight {
		return computeOp{}, 0, 0, false
	}
	for mb := rs.nextF; mb < cfg.MicroBatches; mb++ {
		for v := 0; v < cfg.VirtualStages; v++ {
			g := r + v*cfg.Stages
			if _, done := fTime[g][mb]; done {
				continue
			}
			if g > 0 {
				dep, ready := fTime[g-1][mb]
				if !ready || dep >= now {
					// The head micro-batch is still upstream; later
					// micro-batches cannot overtake it in FIFO order, so wait
					// for a later step.
					return computeOp{}, 0, 0, false
				}
			}
			return computeOp{kind: Forward, mb: mb, v: v}, mb, v, true
		}
	}
	return computeOp{}, 0, 0, false
}

// chooseBackward returns the oldest eligible backward. Eligibility requires
// the local forward and the deeper-stage backward to both have finished at a
// strictly earlier step.
func chooseBackward(cfg Config, r int, rs *rankScheduler, fTime, bTime []map[int]int, now int) (computeOp, int, int, bool) {
	for mb := 0; mb < cfg.MicroBatches; mb++ {
		for v := cfg.VirtualStages - 1; v >= 0; v-- {
			g := r + v*cfg.Stages
			if _, backed := rs.backed[mbChunk{mb, v}]; backed {
				continue
			}
			// FIFO: if the head micro-batch's backward cannot start yet
			// (own forward or deeper backward missing at an earlier step), no
			// later micro-batch may overtake it.
			if _, forwarded := fTime[g][mb]; !forwarded || fTime[g][mb] >= now {
				return computeOp{}, 0, 0, false
			}
			if g < cfg.GlobalStages()-1 {
				t, ok := bTime[g+1][mb]
				if !ok || t >= now {
					return computeOp{}, 0, 0, false
				}
			}
			return computeOp{kind: Backward, mb: mb, v: v}, mb, v, true
		}
	}
	return computeOp{}, 0, 0, false
}

// place records a chosen action at time now on its rank and global maps.
func snapshotTimes(src []map[int]int) []map[int]int {
	out := make([]map[int]int, len(src))
	for g := range src {
		out[g] = make(map[int]int, len(src[g]))
		for k, v := range src[g] {
			out[g][k] = v
		}
	}
	return out
}

func place(cfg Config, r int, rs *rankScheduler, op computeOp, mb, v, now int, target []map[int]int) {
	g := r + v*cfg.Stages
	target[g][mb] = now
	rs.time = now + 1
	rs.ops = append(rs.ops, op)
	rs.opTime = append(rs.opTime, now)
	key := mbChunk{mb: mb, v: v}
	switch op.kind {
	case Forward:
		rs.inflight[key] = struct{}{}
		if v == cfg.VirtualStages-1 {
			rs.nextF++
		}
	case Backward:
		rs.backed[key] = struct{}{}
		delete(rs.inflight, key)
	}
}

// gpipeBound is the peak number of simultaneously retained activation tensors
// under GPipe: every micro-batch stays live until the backward sweep.
func gpipeBound(cfg Config) []int {
	bound := make([]int, cfg.Stages)
	for r := range bound {
		bound[r] = cfg.MicroBatches * cfg.VirtualStages
	}
	return bound
}

// oneF1BBound returns P-r: the classic 1F1B steady-state activation bound
// (warmup forwards on rank r plus the single steady-state forward).
func oneF1BBound(cfg Config) []int {
	bound := make([]int, cfg.Stages)
	for r := range bound {
		bound[r] = cfg.Stages - r
	}
	return bound
}

// interleavedBound returns P*V-r chunk-activation tensors: rank r warms up
// P*V-1-r forwards before its first backward, plus one steady-state forward.
func interleavedBound(cfg Config) []int {
	bound := make([]int, cfg.Stages)
	for r := range bound {
		bound[r] = cfg.Stages*cfg.VirtualStages - r
	}
	return bound
}

// GeneratePlan validates the configuration and builds the full ordered action
// plan (compute plus matched communication rendezvous) for every rank.
func GeneratePlan(cfg Config) (*Plan, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	compute, times, bound, err := buildComputeSchedules(cfg)
	if err != nil {
		return nil, err
	}
	actions := insertCommunication(cfg, compute)

	makespan := 0
	for _, ts := range times {
		if n := len(ts); n > 0 && ts[n-1] > makespan {
			makespan = ts[n-1]
		}
	}
	return &Plan{
		Config:            cfg,
		RankActions:       actions,
		compute:           toActionSchedules(compute),
		computeTime:       times,
		generatorMakespan: makespan,
		inFlightBound:     bound,
	}, nil
}

func toActionSchedules(compute [][]computeOp) [][]Action {
	out := make([][]Action, len(compute))
	for r, ops := range compute {
		out[r] = make([]Action, len(ops))
		for i, op := range ops {
			out[r][i] = Action{Kind: op.kind, MB: op.mb, V: op.v, ChannelID: ""}
		}
	}
	return out
}
