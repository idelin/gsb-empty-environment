package lora

import "sort"

// demandGroup aggregates all queued requests targeting one adapter for a
// scheduling step. Aggregation is the core batching optimization: all
// compatible requests for the same resident LoRA share one slot and one
// forward pass group.
type demandGroup struct {
	adapter AdapterID
	reqs    []*Request
	oldest  Tick
	newest  Tick
	maxSLO  SLO
}

func newDemandGroup(id AdapterID) *demandGroup {
	return &demandGroup{adapter: id, oldest: Tick(1 << 62)}
}

func (g *demandGroup) add(req *Request) {
	g.reqs = append(g.reqs, req)
	if req.Arrival < g.oldest {
		g.oldest = req.Arrival
	}
	if req.Arrival > g.newest {
		g.newest = req.Arrival
	}
	if req.SLO > g.maxSLO {
		g.maxSLO = req.SLO
	}
}

// buildDemandGroups aggregates queued requests by adapter. The returned
// slice is sorted by adapter ID so subsequent ranking is deterministic even
// though the backing map has random iteration order.
func buildDemandGroups(queue []*Request) []*demandGroup {
	byID := make(map[AdapterID]*demandGroup)
	for _, req := range queue {
		g := byID[req.Adapter]
		if g == nil {
			g = newDemandGroup(req.Adapter)
			byID[req.Adapter] = g
		}
		g.add(req)
	}
	groups := make([]*demandGroup, 0, len(byID))
	for _, g := range byID {
		groups = append(groups, g)
	}
	sort.Slice(groups, func(i, j int) bool { return groups[i].adapter < groups[j].adapter })
	return groups
}

// jointScore is the composite priority used by PolicyJoint.
func (p PriorityConfig) jointScore(g *demandGroup, state AdapterState, now Tick) float64 {
	age := now - g.oldest
	score := p.WaitPerTick*float64(age) +
		p.SLOWeight*float64(g.maxSLO) +
		p.CountWeight*float64(len(g.reqs))
	if state == AdapterReady {
		// Residency hit: serving this group avoids a PCIe load entirely.
		score += p.ResidentBonus
	}
	if age >= p.StarvationThreshold {
		// Long-tail cold LoRAs get a dominant boost so no adapter is
		// starved by a stream of high-count hot traffic.
		score += p.StarvationBoost
	}
	return score
}

// rankGroups orders demand groups for one scheduling decision.
//
// PolicyJoint sorts by the composite score descending with deterministic
// tie-breakers (oldest arrival, adapter ID). PolicyResidentFirst implements
// the naive aggregation-only baseline: Ready groups by request count then
// oldest arrival; cold groups by FIFO arrival.
func rankGroups(groups []*demandGroup, stateOf func(AdapterID) AdapterState, now Tick, cfg Config) []*demandGroup {
	ranked := make([]*demandGroup, len(groups))
	copy(ranked, groups)

	if cfg.Policy == PolicyResidentFirst {
		sort.SliceStable(ranked, func(i, j int) bool {
			gi, gj := ranked[i], ranked[j]
			si, sj := stateOf(gi.adapter), stateOf(gj.adapter)
			readyI, readyJ := si == AdapterReady, sj == AdapterReady
			if readyI != readyJ {
				return readyI // resident hits first
			}
			if readyI {
				if len(gi.reqs) != len(gj.reqs) {
					return len(gi.reqs) > len(gj.reqs) // bigger batch payoff
				}
				if gi.oldest != gj.oldest {
					return gi.oldest < gj.oldest
				}
			} else {
				// Cold load admission is plain FIFO by oldest arrival.
				if gi.oldest != gj.oldest {
					return gi.oldest < gj.oldest
				}
				if gi.maxSLO != gj.maxSLO {
					return gi.maxSLO > gj.maxSLO
				}
			}
			return gi.adapter < gj.adapter
		})
		return ranked
	}

	type scored struct {
		g     *demandGroup
		score float64
		age   Tick
	}
	scoredGroups := make([]scored, 0, len(ranked))
	for _, g := range ranked {
		scoredGroups = append(scoredGroups, scored{
			g:     g,
			score: cfg.Priority.jointScore(g, stateOf(g.adapter), now),
			age:   now - g.oldest,
		})
	}
	sort.SliceStable(scoredGroups, func(i, j int) bool {
		a, b := scoredGroups[i], scoredGroups[j]
		if a.score != b.score {
			return a.score > b.score
		}
		if a.g.oldest != b.g.oldest {
			return a.g.oldest < b.g.oldest
		}
		return a.g.adapter < b.g.adapter
	})
	for i, sg := range scoredGroups {
		ranked[i] = sg.g
	}
	return ranked
}
