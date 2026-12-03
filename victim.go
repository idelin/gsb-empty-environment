package wfg

import "sort"

// VictimRank is the deterministic sacrifice preference key. A smaller rank is
// a preferred victim. The comparison order encodes the policy:
//
//  1. fewer modified rows (less work lost on abort),
//  2. later logical start (younger transaction, less invested work),
//  3. not holding a critical bottleneck lock,
//  4. lexicographically smaller TxnID (final deterministic tie break).
type VictimRank struct {
	ModifiedRows int
	StartSeq     uint64
	Critical     bool
	ID           TxnID
}

// RankFor builds the ranking key for transaction info. Missing metadata yields
// the zero value, i.e. the conservative default candidate.
func RankFor(info TxnInfo) VictimRank {
	return VictimRank{
		ModifiedRows: info.ModifiedRows,
		StartSeq:     info.StartSeq,
		Critical:     info.CriticalLock,
		ID:           info.ID,
	}
}

// Less reports whether r is a more preferred victim than o.
func (r VictimRank) Less(o VictimRank) bool {
	if r.ModifiedRows != o.ModifiedRows {
		return r.ModifiedRows < o.ModifiedRows
	}
	if r.StartSeq != o.StartSeq {
		return r.StartSeq > o.StartSeq // later start is preferred
	}
	if r.Critical != o.Critical {
		return !r.Critical // non-critical holder is preferred
	}
	return r.ID < o.ID
}

// Victim is a selected transaction together with the cycle indices (into the
// cycle slice passed to ResolveVictims) that aborting it breaks.
type Victim struct {
	ID     TxnID
	Rank   VictimRank
	Covers []int
}

// ResolveVictims computes the deterministic minimum-cost hitting set of the
// given elementary cycles.
//
// The primary objective is minimum cardinality: the smallest set of
// transactions whose removal intersects every cycle. Overlapping rings that
// share a node therefore resolve to exactly one shared victim when possible,
// and disjoint rings each contribute one victim, avoiding cascading aborts.
//
// Among minimum-cardinality covers the lexicographically smallest sorted
// sequence of VictimRank keys wins, so the cheapest policy candidates are
// chosen deterministically. The exact search is branch-and-bound over an
// uncovered cycle's vertices with bit-set coverage; WFG deadlock families are
// small, and the search is exhaustive.
func ResolveVictims(cycles []Cycle, infos map[TxnID]TxnInfo) []Victim {
	if len(cycles) == 0 {
		return nil
	}

	vertexSet := make(map[TxnID]struct{})
	for _, cy := range cycles {
		for _, id := range cy.Nodes {
			vertexSet[id] = struct{}{}
		}
	}
	vertices := make([]TxnID, 0, len(vertexSet))
	for id := range vertexSet {
		vertices = append(vertices, id)
	}
	sort.Slice(vertices, func(i, j int) bool { return vertices[i] < vertices[j] })

	vertexIndex := make(map[TxnID]int, len(vertices))
	ranks := make([]VictimRank, len(vertices))
	for i, id := range vertices {
		vertexIndex[id] = i
		info := infos[id]
		info.ID = id
		ranks[i] = RankFor(info)
	}

	cycleVertices := make([]bitset, len(cycles))  // cycle -> member vertices
	vertexCycles := make([]bitset, len(vertices)) // vertex -> cycles hit
	for ci, cy := range cycles {
		cycleVertices[ci] = newBitset(len(vertices))
		for _, id := range cy.Nodes {
			vi := vertexIndex[id]
			cycleVertices[ci].set(vi)
			if vertexCycles[vi] == nil {
				vertexCycles[vi] = newBitset(len(cycles))
			}
			vertexCycles[vi].set(ci)
		}
	}
	allCycles := fullBitset(len(cycles))

	chosen := make([]int, 0, 4)
	covered := newBitset(len(cycles))
	var best []int
	var bestKey []VictimRank

	var search func()
	search = func() {
		if bitsetEqual(covered, allCycles) {
			key := sortedRankSequence(chosen, ranks)
			if best == nil ||
				len(chosen) < len(best) ||
				(len(chosen) == len(best) && rankSequenceLess(key, bestKey)) {
				best = append([]int(nil), chosen...)
				bestKey = key
			}
			return
		}
		// Any completion from here adds at least one more vertex; a partial
		// selection already at/above the best cardinality cannot improve it.
		if best != nil && len(chosen) >= len(best) {
			return
		}

		// Branch on the uncovered cycle with the fewest candidate vertices to
		// shrink the search tree; every feasible cover must pick one of them.
		targetCycle := -1
		var candidates []int
		for ci := 0; ci < len(cycles); ci++ {
			if covered.get(ci) {
				continue
			}
			inCycle := make([]int, 0)
			for vi := 0; vi < len(vertices); vi++ {
				if cycleVertices[ci].get(vi) {
					inCycle = append(inCycle, vi)
				}
			}
			if targetCycle == -1 || len(inCycle) < len(candidates) {
				targetCycle = ci
				candidates = inCycle
			}
		}
		// Cheapest candidates first finds a strong incumbent early and makes
		// the explored tie-break order deterministic.
		sort.Slice(candidates, func(i, j int) bool {
			return ranks[candidates[i]].Less(ranks[candidates[j]])
		})

		for _, vi := range candidates {
			chosen = append(chosen, vi)
			saved := append(bitset(nil), covered...)
			covered.or(vertexCycles[vi])
			search()
			copy(covered, saved)
			chosen = chosen[:len(chosen)-1]
		}
	}
	search()

	victims := make([]Victim, 0, len(best))
	for _, vi := range best {
		covers := make([]int, 0)
		for ci := 0; ci < len(cycles); ci++ {
			if vertexCycles[vi].get(ci) {
				covers = append(covers, ci)
			}
		}
		victims = append(victims, Victim{
			ID:     vertices[vi],
			Rank:   ranks[vi],
			Covers: covers,
		})
	}
	sort.Slice(victims, func(i, j int) bool { return victims[i].Rank.Less(victims[j].Rank) })
	return victims
}

// AbortVictims reports every selected victim as aborted to the collector, which
// purges all of their residual wait edges. The coordinator can then re-run
// Detect to confirm the deadlock family is gone.
func AbortVictims(c *Collector, victims []Victim) {
	for _, v := range victims {
		c.Abort(v.ID)
	}
}

func sortedRankSequence(chosen []int, ranks []VictimRank) []VictimRank {
	key := make([]VictimRank, len(chosen))
	for i, vi := range chosen {
		key[i] = ranks[vi]
	}
	sort.Slice(key, func(i, j int) bool { return key[i].Less(key[j]) })
	return key
}

func rankSequenceLess(a, b []VictimRank) bool {
	common := len(a)
	if len(b) < common {
		common = len(b)
	}
	for i := 0; i < common; i++ {
		if a[i] != b[i] {
			return a[i].Less(b[i])
		}
	}
	return len(a) < len(b)
}
