package optimizer

import (
	"fmt"
	"math/bits"
)

// optimizer holds the per-query state of one optimization run.
type optimizer struct {
	q    *Query
	ops  []*joinOp
	card []float64
	dp   [][]*plan
}

// Optimize computes the cheapest physical plan for q, or an error if the
// query is malformed or no valid plan exists (e.g. a disconnected join
// graph - cross products are never generated).
func Optimize(q *Query) (*Plan, error) {
	o, full, err := newOptimizer(q)
	if err != nil {
		return nil, err
	}
	if len(o.dp[full]) == 0 {
		return nil, fmt.Errorf("optimizer: no valid plan exists (is the join graph connected?)")
	}
	return o.pickFinal(full), nil
}

// newOptimizer validates the query and fills the DP table, returning the
// optimizer state (used by tests to inspect the whole Pareto frontier).
func newOptimizer(q *Query) (*optimizer, uint64, error) {
	if err := q.validate(); err != nil {
		return nil, 0, err
	}
	ops, err := buildJoinOps(q)
	if err != nil {
		return nil, 0, err
	}
	n := len(q.Tables)
	base := computeBaseStats(q)
	o := &optimizer{
		q:    q,
		ops:  ops,
		card: computeCardinalities(q, ops, base),
		dp:   make([][]*plan, 1<<n),
	}

	// Base plans: sequential scans (no indexes are modeled).
	for t := 0; t < n; t++ {
		node := &Node{Op: OpScan, Table: t, Card: base[t].card, Cost: q.Tables[t].Rows * cpuPerTuple}
		o.dp[1<<t] = []*plan{{root: node, ops: 1}}
	}

	// Group the DPccp csg-cmp pairs by their union so the DP table can be
	// filled subset by subset.
	adj := buildAdjacency(n, ops)
	byUnion := make(map[uint64][][2]uint64)
	for _, pr := range enumeratePairs(n, adj) {
		u := pr[0] | pr[1]
		byUnion[u] = append(byUnion[u], pr)
	}

	full := uint64(1)<<n - 1
	for size := 2; size <= n; size++ {
		for mask := uint64(1); mask <= full; mask++ {
			if bits.OnesCount64(mask) != size {
				continue
			}
			for _, pr := range byUnion[mask] {
				o.combinePair(pr[0], pr[1])
			}
		}
	}
	return o, full, nil
}

// combinePair generates all physical candidates for the unordered
// connected-complement pair (s1, s2) under every applicable join operator.
func (o *optimizer) combinePair(s1, s2 uint64) {
	union := s1 | s2
	for _, op := range o.ops {
		if op.tes&union != op.tes {
			continue
		}
		if op.typ == LeftOuter {
			// A left outer join may only combine exactly its canonical
			// operands: preserved side on the left, null-supplying side
			// on the right. Any other split would not be equivalent.
			switch {
			case s1 == op.left && s2 == op.rite:
				o.genCandidates(union, op, s1, s2)
			case s2 == op.left && s1 == op.rite:
				o.genCandidates(union, op, s2, s1)
			}
			continue
		}
		// Inner join: applicable iff its SES is split across the pair.
		if op.ses&s1 == 0 || op.ses&s2 == 0 {
			continue
		}
		// Both orientations are generated: they differ in the nested-loop
		// outer side, the hash build side and the merge-join output order.
		o.genCandidates(union, op, s1, s2)
		o.genCandidates(union, op, s2, s1)
	}
}

// genCandidates creates the physical candidates for joining the frontier
// of lm (left) with the frontier of rm (right) via op, and inserts them
// into the Pareto frontier of union.
func (o *optimizer) genCandidates(union uint64, op *joinOp, lm, rm uint64) {
	lefts, rights := o.dp[lm], o.dp[rm]
	if len(lefts) == 0 || len(rights) == 0 {
		return
	}
	cardL, cardR, cardOut := o.card[lm], o.card[rm], o.card[union]

	// Equi predicates that connect the two sides become hash/merge keys;
	// everything else is evaluated as a residual predicate.
	var lkeys, rkeys []ColumnRef
	for _, p := range op.equi {
		lt, rt := uint64(1)<<p.Left.Table, uint64(1)<<p.Right.Table
		switch {
		case lt&lm != 0 && rt&rm != 0:
			lkeys = append(lkeys, p.Left)
			rkeys = append(rkeys, p.Right)
		case rt&lm != 0 && lt&rm != 0:
			lkeys = append(lkeys, p.Right)
			rkeys = append(rkeys, p.Left)
		}
	}
	hasEquiKeys := len(lkeys) > 0

	for _, pl := range lefts {
		for _, pr := range rights {
			// Nested-loop join: always applicable; preserves the order of
			// its outer (left) input. For a left outer join the left input
			// is the preserved side, as required.
			nljCost := pl.root.Cost + pr.root.Cost + cardL*cardR*cpuPerTuple
			o.add(union, &Node{
				Op: OpNestedLoopJoin, JoinID: op.id,
				Card: cardOut, Cost: nljCost,
				Left: pl.root, Right: pr.root,
			}, pl.order, pl, pr)

			if hasEquiKeys {
				// Hash join: build on the right input (the alternative is
				// generated via the swapped orientation). For a left outer
				// join the right input is the null-supplying side, which is
				// exactly the side a hash outer join must build on.
				hjCost := pl.root.Cost + pr.root.Cost +
					(cardL+cardR)*cpuPerTuple +
					hashSpillPenalty(cardR, cardL, o.q.MemTuples)
				o.add(union, &Node{
					Op: OpHashJoin, JoinID: op.id,
					Card: cardOut, Cost: hjCost,
					BuildLeft: false,
					Left:      pl.root, Right: pr.root,
				}, nil, pl, pr)

				// Sort-merge join: inputs must be ordered on the join keys;
				// an input already providing the required order avoids the
				// explicit Sort. The output is ordered on the left keys.
				_, left := wrapSort(pl, lkeys, cardL)
				_, right := wrapSort(pr, rkeys, cardR)
				smjCost := left.root.Cost + right.root.Cost +
					(cardL+cardR)*cpuPerTuple
				o.add(union, &Node{
					Op: OpSortMergeJoin, JoinID: op.id,
					Card: cardOut, Cost: smjCost,
					Left: left.root, Right: right.root,
				}, lkeys, left, right)
			}
		}
	}
}

// wrapSort returns p unchanged if it already provides the required key
// order, otherwise a copy of p wrapped in an explicit Sort operator.
func wrapSort(p *plan, keys []ColumnRef, card float64) (float64, *plan) {
	if provides(p.order, keys) {
		return 0, p
	}
	sc := sortCost(card)
	node := &Node{Op: OpSort, Keys: keys, Card: card, Cost: p.root.Cost + sc, Left: p.root}
	return sc, &plan{root: node, order: keys, sorts: p.sorts + 1, ops: p.ops + 1}
}

// add inserts one candidate into the frontier of mask.
func (o *optimizer) add(mask uint64, root *Node, order []ColumnRef, left, right *plan) {
	p := &plan{
		root:  root,
		order: order,
		sorts: left.sorts + right.sorts,
		ops:   left.ops + right.ops + 1,
	}
	o.dp[mask] = insertPlan(o.dp[mask], p)
}

// pickFinal selects the cheapest plan for the full table set, adding a
// top-level Sort unless the plan already provides the required order.
func (o *optimizer) pickFinal(full uint64) *Plan {
	want := o.q.OrderBy
	card := o.card[full]
	var best *plan
	var bestTotal float64
	for _, p := range o.dp[full] {
		total := p.root.Cost
		if !provides(p.order, want) {
			total += sortCost(card)
		}
		if best == nil || total < bestTotal ||
			(total == bestTotal && finalTieBreak(p, best)) {
			best, bestTotal = p, total
		}
	}
	root := best.root
	if !provides(best.order, want) {
		root = &Node{Op: OpSort, Keys: want, Card: card, Cost: bestTotal, Left: root}
	}
	return &Plan{Root: root, TotalCost: bestTotal, Rows: card}
}

// finalTieBreak applies the plan tie-breaking order at the top level:
// fewer Sort operators, fewer total operators, smaller fingerprint.
func finalTieBreak(a, b *plan) bool {
	return a.better(b)
}
