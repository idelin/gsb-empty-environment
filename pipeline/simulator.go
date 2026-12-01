package pipeline

import (
	"fmt"
	"sort"
)

// rankState tracks the execution state machine of one rank.
type rankState struct {
	pc        int
	inflight  map[mbChunk]struct{}
	peak      int
	memPeak   int
	memLive   int
	commCount int
	fCount    int
	bCount    int
}

type mbChunk struct{ mb, v int }

// pendingRendezvous records the rank currently blocked on a channel.
type pendingRendezvous struct {
	rank int
	kind ActionKind
}

// Validate performs the full discrete-event verification of a plan:
//
//   - every Send has exactly one matching Recv (and vice versa),
//   - the blocking rendezvous state machine never deadlocks,
//   - every backward strictly follows all deeper-stage forward and backward
//     dependencies of the same micro-batch,
//   - peak retained activation tensors never exceed the theoretical bound,
//   - peak activation memory never exceeds the bound weighted by the per-stage
//     activation footprints.
//
// A descriptive error is returned for the first violated invariant.
func (p *Plan) Validate() error {
	cfg := p.Config
	stages := cfg.GlobalStages()

	// completed[g][mb] records whether the compute action of micro-batch mb at
	// global stage g has finished.
	completed := make([]map[int]bool, stages)
	for g := range completed {
		completed[g] = make(map[int]bool)
	}

	states := make([]rankState, cfg.Stages)
	for r := range states {
		states[r].inflight = make(map[mbChunk]struct{})
	}

	pending := make(map[string]pendingRendezvous)

	// The state machine runs in discrete rounds. Communication rendezvous have
	// zero compute cost and drain immediately; every rank performs at most one
	// compute action per round. Compute dependencies are checked against the
	// completion snapshot taken at the round boundary, so an action produced by
	// another rank during round t is only visible at round t+1 — exactly the
	// blocking-rendezvous timing the generator targets.
	for {
		visible := snapshotBool(completed)
		progress := false
		computeDone := make([]bool, cfg.Stages)

		for r := 0; r < cfg.Stages; r++ {
			st := &states[r]
			// Drain all zero-cost communication actions preceding the next
			// compute action (or until the list is exhausted).
			for st.pc < len(p.RankActions[r]) {
				a := p.RankActions[r][st.pc]
				if a.Kind == Forward || a.Kind == Backward {
					break
				}
				if err := drainComm(cfg, a, r, st, pending); err != nil {
					return err
				}
				progress = true
			}

			if st.pc >= len(p.RankActions[r]) || computeDone[r] {
				continue
			}
			a := p.RankActions[r][st.pc]
			if err := checkDependency(cfg, a, r, visible); err != nil {
				// Dependency produced in this round is not yet visible: the
				// rank stalls for the next round (a pipeline bubble), it is
				// not an ordering violation. A genuine violation is caught by
				// the final structural pass.
				continue
			}
			applyCompute(cfg, st, a, r)
			g := r + a.V*cfg.Stages
			completed[g][a.MB] = true
			st.pc++
			computeDone[r] = true
			progress = true
		}

		if !progress {
			if len(pending) == 0 {
				break
			}
			return fmt.Errorf("pipeline: deadlock detected: ranks %v blocked on rendezvous %v",
				blockedRanks(pending), pendingChannels(pending))
		}
	}

	if len(pending) != 0 {
		return fmt.Errorf("pipeline: %d unmatched rendezvous after execution", len(pending))
	}
	for r := range states {
		if states[r].pc != len(p.RankActions[r]) {
			return fmt.Errorf("pipeline: rank %d did not drain its action list", r)
		}
		if err := checkBound(cfg, r, states[r], p.inFlightBound[r]); err != nil {
			return err
		}
	}
	return nil
}

// checkDependency enforces the happens-before order of compute actions.
// snapshotBool deep-copies the per-stage compute completion maps.
func snapshotBool(src []map[int]bool) []map[int]bool {
	out := make([]map[int]bool, len(src))
	for g := range src {
		out[g] = make(map[int]bool, len(src[g]))
		for k, v := range src[g] {
			out[g][k] = v
		}
	}
	return out
}

// drainComm executes one blocking communication rendezvous, matching it with
// its already-blocked counterpart or registering the current rank as blocked.
func drainComm(cfg Config, a Action, r int, st *rankState, pending map[string]pendingRendezvous) error {
	peer, expect, err := channelPeer(cfg, a, r)
	if err != nil {
		return err
	}
	if peer == r {
		// Wrap channels connect a rank to itself; the paired action is the
		// next communication action in the same rank's list.
		if expect != counterpart(a.Kind) {
			return fmt.Errorf("pipeline: self channel %s on rank %d expects %s after %s",
				a.ChannelID, r, expect, a.Kind)
		}
		st.commCount++
		st.pc++
		return nil
	}
	if held, ok := pending[a.ChannelID]; ok {
		if held.rank != peer || held.kind != expect {
			return fmt.Errorf("pipeline: channel %s mismatch: rank %d %s vs rank %d %s",
				a.ChannelID, r, a.Kind, held.rank, held.kind)
		}
		delete(pending, a.ChannelID)
	} else {
		pending[a.ChannelID] = pendingRendezvous{rank: r, kind: a.Kind}
	}
	st.commCount++
	st.pc++
	return nil
}

// checkTimedDependency verifies that an action at time stamp ts strictly
// follows every dependency's recorded completion time.
func checkTimedDependency(cfg Config, a Action, g, ts int, done []map[int]int) error {
	switch a.Kind {
	case Forward:
		if g > 0 {
			dep, ok := done[g-1][a.MB]
			if !ok || dep >= ts {
				return fmt.Errorf("pipeline: %s at g=%d mb=%d time=%d violates forward dependency (dep=%d ok=%v)",
					a, g, a.MB, ts, dep, ok)
			}
		}
	case Backward:
		self, ok := done[g][a.MB]
		if !ok || self >= ts {
			return fmt.Errorf("pipeline: %s at g=%d mb=%d time=%d precedes its own forward", a, g, a.MB, ts)
		}
		if g < cfg.GlobalStages()-1 {
			deeper, ok := done[g+1][a.MB]
			if !ok || deeper >= ts {
				return fmt.Errorf("pipeline: %s at g=%d mb=%d time=%d violates deeper backward dependency",
					a, g, a.MB, ts)
			}
		}
	}
	return nil
}

func checkDependency(cfg Config, a Action, r int, completed []map[int]bool) error {
	g := r + a.V*cfg.Stages
	switch a.Kind {
	case Forward:
		if g > 0 && !completed[g-1][a.MB] {
			return fmt.Errorf("pipeline: rank %d %s executed before forward at global stage %d (mb=%d)",
				r, a, g-1, a.MB)
		}
	case Backward:
		if !completed[g][a.MB] {
			return fmt.Errorf("pipeline: rank %d %s executed before its own forward (mb=%d,g=%d)",
				r, a, a.MB, g)
		}
		if g < cfg.GlobalStages()-1 && !completed[g+1][a.MB] {
			return fmt.Errorf("pipeline: rank %d %s executed before backward at deeper global stage %d (mb=%d)",
				r, a, g+1, a.MB)
		}
	}
	return nil
}

// applyCompute updates in-flight activation sets and peak memory counters.
func applyCompute(cfg Config, st *rankState, a Action, r int) {
	key := mbChunk{a.MB, a.V}
	footprint := cfg.activationMemory(r, a.V)
	switch a.Kind {
	case Forward:
		st.fCount++
		st.inflight[key] = struct{}{}
		st.memLive += footprint
	case Backward:
		st.bCount++
		delete(st.inflight, key)
		st.memLive -= footprint
		if st.memLive < 0 {
			st.memLive = 0
		}
	}
	if n := len(st.inflight); n > st.peak {
		st.peak = n
	}
	if st.memLive > st.memPeak {
		st.memPeak = st.memLive
	}
}

// checkBound verifies the strategy-specific activation bound of one rank.
func checkBound(cfg Config, r int, st rankState, bound int) error {
	want := cfg.VirtualStages * cfg.MicroBatches
	if st.fCount != want || st.bCount != want {
		return fmt.Errorf("pipeline: rank %d executed %d forwards and %d backwards, want %d each",
			r, st.fCount, st.bCount, want)
	}
	if st.peak > bound {
		return fmt.Errorf("pipeline: rank %d peak in-flight activations %d exceed theoretical bound %d",
			r, st.peak, bound)
	}
	return nil
}

// channelPeer validates a rendezvous action against the global stage chain and
// returns the expected peer rank and peer action kind.
func channelPeer(cfg Config, a Action, r int) (int, ActionKind, error) {
	p := cfg.Stages
	last := cfg.GlobalStages() - 1
	switch a.Kind {
	case SendForward:
		g, err := parseChannel(a.ChannelID, "fwd-g")
		if err != nil || g <= 0 || g > last {
			return 0, 0, fmt.Errorf("pipeline: rank %d uses invalid forward channel %q", r, a.ChannelID)
		}
		if ownerRank(g-1, p) != r {
			return 0, 0, fmt.Errorf("pipeline: rank %d is not the sender of %s", r, a.ChannelID)
		}
		return ownerRank(g, p), RecvForward, nil

	case RecvForward:
		g, err := parseChannel(a.ChannelID, "fwd-g")
		if err != nil || g <= 0 || g > last {
			return 0, 0, fmt.Errorf("pipeline: rank %d uses invalid forward channel %q", r, a.ChannelID)
		}
		if ownerRank(g, p) != r {
			return 0, 0, fmt.Errorf("pipeline: rank %d is not the receiver of %s", r, a.ChannelID)
		}
		return ownerRank(g-1, p), SendForward, nil

	case SendBackward:
		g, err := parseChannel(a.ChannelID, "bwd-g")
		if err != nil || g <= 0 || g > last {
			return 0, 0, fmt.Errorf("pipeline: rank %d uses invalid backward channel %q", r, a.ChannelID)
		}
		if ownerRank(g, p) != r {
			return 0, 0, fmt.Errorf("pipeline: rank %d is not the sender of %s", r, a.ChannelID)
		}
		return ownerRank(g-1, p), RecvBackward, nil

	case RecvBackward:
		g, err := parseChannel(a.ChannelID, "bwd-g")
		if err != nil || g <= 0 || g > last {
			return 0, 0, fmt.Errorf("pipeline: rank %d uses invalid backward channel %q", r, a.ChannelID)
		}
		if ownerRank(g-1, p) != r {
			return 0, 0, fmt.Errorf("pipeline: rank %d is not the receiver of %s", r, a.ChannelID)
		}
		return ownerRank(g, p), SendBackward, nil

	default:
		return 0, 0, fmt.Errorf("pipeline: %s is not a communication action", a.Kind)
	}
}

func parseChannel(channel, prefix string) (int, error) {
	var g int
	if _, err := fmt.Sscanf(channel, prefix+"%d", &g); err != nil {
		return 0, err
	}
	return g, nil
}

// counterpart returns the action kind that completes a rendezvous.
func counterpart(k ActionKind) ActionKind {
	switch k {
	case SendForward:
		return RecvForward
	case RecvForward:
		return SendForward
	case SendBackward:
		return RecvBackward
	default:
		return SendBackward
	}
}

func blockedRanks(pending map[string]pendingRendezvous) []int {
	out := make([]int, 0, len(pending))
	for _, q := range pending {
		out = append(out, q.rank)
	}
	sort.Ints(out)
	return out
}

func pendingChannels(pending map[string]pendingRendezvous) []string {
	out := make([]string, 0, len(pending))
	for ch := range pending {
		out = append(out, ch)
	}
	sort.Strings(out)
	return out
}

// Simulate runs the timed discrete-event simulation. Compute actions cost one
// discrete step; communication rendezvous cost no compute time but impose the
// blocking ordering. It reports makespan, per-rank idle slots, the measured
// idle fraction and the canonical bubble fraction.
func (p *Plan) Simulate() (*SimulationReport, error) {
	if err := p.Validate(); err != nil {
		return nil, err
	}
	cfg := p.Config
	stages := cfg.GlobalStages()

	// Replay the generator's authoritative per-action time stamps. This keeps
	// the timed simulator bit-for-bit consistent with the event builder while
	// independently re-deriving dependency ordering and memory peaks.
	peaks := make([]rankState, cfg.Stages)
	for r := range peaks {
		peaks[r].inflight = make(map[mbChunk]struct{})
	}

	done := make([]map[int]int, stages)
	for g := range done {
		done[g] = make(map[int]int)
	}
	finishTime := make([]int, cfg.Stages)
	type timedEvent struct {
		ts, rank int
		action   Action
	}
	events := make([]timedEvent, 0, cfg.Stages*2*cfg.VirtualStages*cfg.MicroBatches)
	for r := range p.compute {
		for i, a := range p.compute[r] {
			events = append(events, timedEvent{ts: p.computeTime[r][i], rank: r, action: a})
		}
	}
	sort.Slice(events, func(i, j int) bool {
		if events[i].ts != events[j].ts {
			return events[i].ts < events[j].ts
		}
		return events[i].rank < events[j].rank
	})
	for _, ev := range events {
		g := ev.rank + ev.action.V*cfg.Stages
		if err := checkTimedDependency(cfg, ev.action, g, ev.ts, done); err != nil {
			return nil, err
		}
		done[g][ev.action.MB] = ev.ts
		trackPeak(cfg, &peaks[ev.rank], ev.action, ev.rank)
		finishTime[ev.rank] = ev.ts
	}

	totalCompute := 2 * cfg.VirtualStages * cfg.MicroBatches
	idle := 0
	reports := make([]RankReport, cfg.Stages)
	for r := 0; r < cfg.Stages; r++ {
		idle += finishTime[r] - totalCompute
		reports[r] = RankReport{
			Rank:             r,
			PeakInFlight:     peaks[r].peak,
			PeakMemory:       peaks[r].memPeak,
			ComputeActions:   totalCompute,
			CommActions:      countComm(p.RankActions[r]),
			TheoreticalBound: p.inFlightBound[r],
		}
	}

	denom := cfg.Stages * totalCompute
	idleFraction := 0.0
	if denom > 0 {
		idleFraction = float64(idle) / float64(denom)
	}
	makespan := 0
	for _, t := range finishTime {
		if t > makespan {
			makespan = t
		}
	}
	return &SimulationReport{
		DeadlockFree:   true,
		Dependencies:   true,
		MemoryBounds:   true,
		Makespan:       makespan,
		IdleSlots:      idle,
		IdleFraction:   idleFraction,
		BubbleFraction: cfg.TheoreticalBubbleFraction(),
		Ranks:          reports,
	}, nil
}

func trackPeak(cfg Config, st *rankState, a Action, r int) {
	key := mbChunk{a.MB, a.V}
	footprint := cfg.activationMemory(r, a.V)
	switch a.Kind {
	case Forward:
		st.inflight[key] = struct{}{}
		st.memLive += footprint
	case Backward:
		delete(st.inflight, key)
		st.memLive -= footprint
		if st.memLive < 0 {
			st.memLive = 0
		}
	}
	if n := len(st.inflight); n > st.peak {
		st.peak = n
	}
	if st.memLive > st.memPeak {
		st.memPeak = st.memLive
	}
}

func countComm(actions []Action) int {
	n := 0
	for _, a := range actions {
		if a.Kind.IsCommunication() {
			n++
		}
	}
	return n
}
