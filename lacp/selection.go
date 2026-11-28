package lacp

import "sort"

// compatKey identifies the partner-identity group a port belongs to. Two ports
// may only share an aggregator when their partner System, Key and Aggregation
// flag are identical.
type compatKey struct {
	sysPriority uint16
	system      [6]byte
	key         uint16
	aggregation bool
}

func (p *Port) selectionEligible() bool {
	return p.enabled && !p.lacpDisabled && p.rx == RXCurrent && p.partnerValid
}

// runSelection arbitrates SELECTED / STANDBY / UNSELECTED. Only one
// compatibility group may attach to the aggregator; an individual link
// (partner Aggregation=0) can never share an aggregator with another link.
func (g *Group) runSelection() {
	buckets := make(map[compatKey][]*Port)
	var order []compatKey

	for _, p := range g.ports {
		if !p.selectionEligible() {
			g.assign(p, SelectionUnselected)
			continue
		}
		key := compatKey{
			sysPriority: p.partner.SystemPriority,
			system:      p.partner.System,
			key:         p.partner.Key,
			aggregation: p.partner.State.Has(StateAggregation),
		}
		// An individual link (partner Aggregation=0) can never be bundled
		// onto a shared aggregator, even as the sole member.
		if !key.aggregation {
			g.assign(p, SelectionUnselected)
			continue
		}
		if _, seen := buckets[key]; !seen {
			order = append(order, key)
		}
		buckets[key] = append(buckets[key], p)
	}

	// Deterministic standard ordering: (PortPriority, PortNumber) ascending.
	for _, key := range order {
		sort.SliceStable(buckets[key], func(i, j int) bool {
			a, b := buckets[key][i], buckets[key][j]
			if a.cfg.Priority != b.cfg.Priority {
				return a.cfg.Priority < b.cfg.Priority
			}
			return a.cfg.Number < b.cfg.Number
		})
	}

	dominant, ok := chooseDominantBucket(order, buckets)
	if !ok {
		return
	}

	members := buckets[dominant]
	maxActive := g.cfg.MaxActiveLinks
	if maxActive <= 0 || maxActive > len(members) {
		maxActive = len(members)
	}

	for i, p := range members {
		if i < maxActive {
			g.assign(p, SelectionSelected)
		} else {
			g.assign(p, SelectionStandby)
		}
	}

	// Ports in every other compatibility group are unselected.
	for _, key := range order {
		if key == dominant {
			continue
		}
		for _, p := range buckets[key] {
			g.assign(p, SelectionUnselected)
		}
	}
}

// chooseDominantBucket deterministically selects which compatibility group owns
// the aggregator: largest group first, aggregatable links preferred, then the
// lowest (priority, port) member.
func chooseDominantBucket(order []compatKey, buckets map[compatKey][]*Port) (compatKey, bool) {
	var best compatKey
	bestScore := -1
	found := false
	for _, key := range order {
		members := buckets[key]
		if len(members) == 0 {
			continue
		}
		score := len(members)
		if key.aggregation {
			score++
		}
		head := members[0]
		switch {
		case !found:
			found = true
			best, bestScore = key, score
		case score > bestScore:
			best, bestScore = key, score
		case score == bestScore:
			bh := buckets[best][0]
			if head.cfg.Priority < bh.cfg.Priority ||
				(head.cfg.Priority == bh.cfg.Priority && head.cfg.Number < bh.cfg.Number) {
				best, bestScore = key, score
			}
		}
	}
	return best, found
}

func (g *Group) assign(p *Port, sel Selection) {
	if p.selection == sel {
		return
	}
	p.selection = sel
	p.ntt = true
	if g.cfg.OnSelectionChange != nil {
		g.cfg.OnSelectionChange(p.cfg.Number, sel)
	}
}
