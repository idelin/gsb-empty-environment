package zero3

import (
	"fmt"
	"sort"
)

// Result is the output of Simulate: the execution timeline, the total step
// time, the exact peak memory breakdown and prefetch throttling statistics.
type Result struct {
	Ops              []Op         // execution timeline (compute + comm streams)
	TotalTime        float64      // total optimizer-step duration
	Peak             MemBreakdown // peak memory composition and its time point
	Samples          []MemSample  // exact memory composition at every event time
	PrefetchDegraded int          // prefetch attempts throttled by memBudget
	OOM              bool         // a mandatory allocation exceeded memBudget
	Violations       []string
}

const eps = 1e-9

// Validate checks the event dependency graph for deadlocks (cycles), illegal
// WaitEvent timing, and per-parameter data races: every compute use of a full
// parameter must happen after its AllGather and before its Release, and
// materialization intervals of the same parameter must never overlap.
func (r *Result) Validate() error {
	if err := r.checkAcyclic(); err != nil {
		return err
	}
	for _, op := range r.Ops {
		for _, d := range op.Waits {
			if d < 0 || d >= len(r.Ops) {
				return fmt.Errorf("op %d (%s) waits on invalid op %d", op.ID, op.Kind, d)
			}
			if r.Ops[d].End > op.Start+eps {
				return fmt.Errorf("op %d (%s) starts at %v before dependency op %d (%s) completes at %v",
					op.ID, op.Kind, op.Start, d, r.Ops[d].Kind, r.Ops[d].End)
			}
		}
	}
	return r.checkParamLifetimes()
}

// checkAcyclic runs Kahn's algorithm over the WaitEvent graph.
func (r *Result) checkAcyclic() error {
	n := len(r.Ops)
	indeg := make([]int, n)
	adj := make([][]int, n)
	for _, op := range r.Ops {
		for _, d := range op.Waits {
			if d < 0 || d >= n {
				return fmt.Errorf("op %d waits on invalid op %d", op.ID, d)
			}
			adj[d] = append(adj[d], op.ID)
			indeg[op.ID]++
		}
	}
	var queue []int
	for i := 0; i < n; i++ {
		if indeg[i] == 0 {
			queue = append(queue, i)
		}
	}
	seen := 0
	for len(queue) > 0 {
		u := queue[0]
		queue = queue[1:]
		seen++
		for _, v := range adj[u] {
			indeg[v]--
			if indeg[v] == 0 {
				queue = append(queue, v)
			}
		}
	}
	if seen != n {
		return fmt.Errorf("event dependency graph has a cycle: %d of %d ops reachable", seen, n)
	}
	return nil
}

// checkParamLifetimes verifies, per parameter, that gathers, compute uses and
// releases form non-overlapping [gatherEnd, releaseTime] intervals that cover
// every compute use exactly once.
func (r *Result) checkParamLifetimes() error {
	type interval struct{ ready, released float64 }
	gathers := map[int][]Op{}
	releases := map[int][]Op{}
	uses := map[int][]Op{}
	for _, op := range r.Ops {
		switch op.Kind {
		case OpAllGather:
			gathers[op.Param] = append(gathers[op.Param], op)
		case OpRelease:
			releases[op.Param] = append(releases[op.Param], op)
		case OpForward, OpRecompute, OpBackward:
			for _, p := range op.Params {
				uses[p] = append(uses[p], op)
			}
		}
	}
	byStart := func(ops []Op) {
		sort.Slice(ops, func(i, j int) bool { return ops[i].Start < ops[j].Start })
	}
	for p, gs := range gathers {
		rs := releases[p]
		if len(gs) != len(rs) {
			return fmt.Errorf("param %d: %d AllGathers but %d Releases", p, len(gs), len(rs))
		}
		byStart(gs)
		byStart(rs)
		intervals := make([]interval, len(gs))
		for i := range gs {
			if rs[i].Start < gs[i].End-eps {
				return fmt.Errorf("param %d: Release at %v before AllGather completes at %v",
					p, rs[i].Start, gs[i].End)
			}
			if i > 0 && gs[i].Start < intervals[i-1].released-eps {
				return fmt.Errorf("param %d: overlapping materializations (re-gather at %v before release at %v)",
					p, gs[i].Start, intervals[i-1].released)
			}
			intervals[i] = interval{ready: gs[i].End, released: rs[i].Start}
		}
		for _, u := range uses[p] {
			ok := false
			for _, iv := range intervals {
				if iv.ready <= u.Start+eps && u.End <= iv.released+eps {
					ok = true
					break
				}
			}
			if !ok {
				return fmt.Errorf("param %d: %s op %d [%v,%v] runs outside any gathered interval (data race)",
					p, u.Kind, u.ID, u.Start, u.End)
			}
		}
	}
	return nil
}
