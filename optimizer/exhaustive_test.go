package optimizer

import (
	"math"
	"math/bits"
	"math/rand"
	"testing"
)

// bfPlan is a brute-force candidate: cost plus provided order only.
type bfPlan struct {
	cost  float64
	order []ColumnRef
}

// bruteForceOptimal computes the optimum total cost by exhaustive dynamic
// programming over ALL submask splits (not just DPccp pairs) and WITHOUT
// Pareto pruning. It explores the same logical search space (same TES/SES
// validity rules, same physical operators and cost formulas) and therefore
// serves as an independent optimality oracle for the DPccp-based
// optimizer: the two must agree on the optimal cost for every query.
func bruteForceOptimal(t *testing.T, q *Query) float64 {
	t.Helper()
	if err := q.validate(); err != nil {
		t.Fatalf("invalid query: %v", err)
	}
	ops, err := buildJoinOps(q)
	if err != nil {
		t.Fatalf("invalid query: %v", err)
	}
	n := len(q.Tables)
	base := computeBaseStats(q)
	card := computeCardinalities(q, ops, base)
	full := uint64(1)<<n - 1

	plans := make(map[uint64][]bfPlan)
	for i := 0; i < n; i++ {
		plans[uint64(1)<<i] = []bfPlan{{cost: q.Tables[i].Rows * cpuPerTuple}}
	}

	add := func(mask uint64, p bfPlan) {
		// Deduplicate only identical (cost, order) entries; no dominance
		// pruning is applied anywhere.
		for _, e := range plans[mask] {
			if e.cost == p.cost && provides(e.order, p.order) && provides(p.order, e.order) {
				return
			}
		}
		plans[mask] = append(plans[mask], p)
	}

	gen := func(op *joinOp, lm, rm uint64) {
		cardL, cardR := card[lm], card[rm]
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
		for _, pl := range plans[lm] {
			for _, pr := range plans[rm] {
				// Nested-loop join.
				add(lm|rm, bfPlan{
					cost:  pl.cost + pr.cost + cardL*cardR*cpuPerTuple,
					order: pl.order,
				})
				if len(lkeys) == 0 {
					continue
				}
				// Hash join (build on the right).
				add(lm|rm, bfPlan{
					cost: pl.cost + pr.cost + (cardL+cardR)*cpuPerTuple +
						hashSpillPenalty(cardR, cardL, q.MemTuples),
				})
				// Sort-merge join.
				sl := 0.0
				if !provides(pl.order, lkeys) {
					sl = sortCost(cardL)
				}
				sr := 0.0
				if !provides(pr.order, rkeys) {
					sr = sortCost(cardR)
				}
				add(lm|rm, bfPlan{
					cost:  pl.cost + pr.cost + sl + sr + (cardL+cardR)*cpuPerTuple,
					order: lkeys,
				})
			}
		}
	}

	for size := 2; size <= n; size++ {
		for mask := uint64(1); mask <= full; mask++ {
			if bits.OnesCount64(mask) != size {
				continue
			}
			lowest := mask & -mask
			for s1 := (mask - 1) & mask; s1 != 0; s1 = (s1 - 1) & mask {
				if s1&lowest == 0 {
					continue // each unordered split once
				}
				s2 := mask &^ s1
				if s2 == 0 {
					continue
				}
				for _, op := range ops {
					if op.tes&mask != op.tes {
						continue
					}
					if op.typ == LeftOuter {
						switch {
						case s1 == op.left && s2 == op.rite:
							gen(op, s1, s2)
						case s2 == op.left && s1 == op.rite:
							gen(op, s2, s1)
						}
						continue
					}
					if op.ses&s1 == 0 || op.ses&s2 == 0 {
						continue
					}
					gen(op, s1, s2)
					gen(op, s2, s1)
				}
			}
		}
	}

	best := math.Inf(1)
	for _, p := range plans[full] {
		total := p.cost
		if !provides(p.order, q.OrderBy) {
			total += sortCost(card[full])
		}
		if total < best {
			best = total
		}
	}
	if math.IsInf(best, 1) {
		t.Fatalf("brute force found no plan")
	}
	return best
}

// TestExhaustiveOptimality compares the DPccp optimizer against the
// brute-force oracle on random queries with up to 6 tables: chains, stars,
// cycles, outer joins, filters, theta predicates, ORDER BY and memory
// limits are all covered by the random generator.
func TestExhaustiveOptimality(t *testing.T) {
	rnd := rand.New(rand.NewSource(42))
	for iter := 0; iter < 300; iter++ {
		n := 2 + rnd.Intn(5) // 2..6 tables
		q := randomQuery(rnd, n, true)
		plan, err := Optimize(q)
		if err != nil {
			t.Fatalf("iter %d: %v", iter, err)
		}
		validatePlanStructure(t, q, plan)
		want := bruteForceOptimal(t, q)
		got := plan.TotalCost
		if math.Abs(got-want) > 1e-6*math.Max(1, math.Abs(want)) {
			t.Fatalf("iter %d: optimizer cost %v, brute-force optimum %v\nplan:\n%s",
				iter, got, want, plan)
		}
	}
}
