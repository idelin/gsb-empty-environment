package optimizer

import "math"

// Cost model. All costs are expressed in abstract tuple-processing units
// (cpuPerTuple = 1). The formulas are deliberately simple and documented
// here and in README.md:
//
//	scan cost          = rows(table)                                  (sequential scan)
//	filter selectivity = 1/NDV for "=", 1/3 for range ops (or explicit)
//	equi-join card     = cardL * cardR / max(NDV_l, NDV_r) per key pair
//	theta-join sel     = 1/3 per predicate
//	left-outer card    = max(inner card, card of the preserved side)
//	sort cost(n)       = n*log2(n) + n            (0 for n <= 1)
//	NLJ cost           = costL + costR + cardL*cardR
//	HJ  cost           = costL + costR + cardBuild + cardProbe + spill
//	SMJ cost           = costL + costR + cardL + cardR + sortL + sortR
//	HJ  spill          = 2*(cardBuild+cardProbe)*(cardBuild/mem - 1) if
//	                     cardBuild > mem, else 0   (grace-hash style extra
//	                     write+read passes, scaled by the overflow ratio)
const cpuPerTuple = 1.0

// thetaSelectivity is the selectivity of a non-equi join predicate.
const thetaSelectivity = 1.0 / 3.0

// rangeSelectivity is the selectivity of a non-equality single-table filter.
const rangeSelectivity = 1.0 / 3.0

// sortCost estimates the cost of sorting n tuples.
func sortCost(n float64) float64 {
	if n <= 1 {
		return 0
	}
	return n*math.Log2(n) + n
}

// hashSpillPenalty returns the extra cost of a hash join whose build side
// does not fit the memory budget (in tuples).
func hashSpillPenalty(buildCard, probeCard, memTuples float64) float64 {
	if memTuples <= 0 || buildCard <= memTuples {
		return 0
	}
	ratio := buildCard / memTuples
	return 2 * (buildCard + probeCard) * (ratio - 1)
}

// baseStats holds per-table statistics after single-table filters.
type baseStats struct {
	card float64
	ndv  []float64 // per column, after filters
}

// computeBaseStats derives filtered cardinalities and NDVs for each table.
func computeBaseStats(q *Query) []baseStats {
	stats := make([]baseStats, len(q.Tables))
	for t := range q.Tables {
		tbl := &q.Tables[t]
		card := tbl.Rows
		ndv := make([]float64, len(tbl.Columns))
		for c := range tbl.Columns {
			ndv[c] = math.Max(tbl.Columns[c].NDV, 1)
		}
		if len(q.Filters) > 0 {
			for _, f := range q.Filters[t] {
				sel := f.Selectivity
				if sel <= 0 {
					if f.Op == PredEq {
						sel = 1 / ndv[f.Column.Column]
					} else {
						sel = rangeSelectivity
					}
				}
				card *= sel
				if f.Op == PredEq {
					ndv[f.Column.Column] = 1
				}
			}
		}
		for c := range ndv {
			ndv[c] = math.Min(ndv[c], math.Max(card, 1))
		}
		stats[t] = baseStats{card: card, ndv: ndv}
	}
	return stats
}

// selectivity returns the combined selectivity of one join operator.
func (o *joinOp) selectivity(base []baseStats) float64 {
	sel := 1.0
	for _, p := range o.equi {
		vl := base[p.Left.Table].ndv[p.Left.Column]
		vr := base[p.Right.Table].ndv[p.Right.Column]
		sel /= math.Max(math.Max(vl, vr), 1)
	}
	for range o.theta {
		sel *= thetaSelectivity
	}
	return sel
}

// computeCardinalities returns the estimated output cardinality of every
// table subset. The estimate depends only on the subset (not on the join
// order), which makes Pareto pruning within one subset sound:
//
//	card(S) = prod(baseCard(t) for t in S)
//	          * prod(sel(j) for joins j with TES(j) subset of S)
//	and, for every left outer join j inside S,
//	card(S) = max(card(S), card(leftTables(j)))
//
// A join j fires inside every plan covering S iff TES(j) ⊆ S (see the
// pigeonhole argument in optimize.go), so the product is well defined.
func computeCardinalities(q *Query, ops []*joinOp, base []baseStats) []float64 {
	n := len(q.Tables)
	size := 1 << n
	card := make([]float64, size)
	sel := make([]float64, len(ops))
	for i, op := range ops {
		sel[i] = op.selectivity(base)
	}
	for mask := 1; mask < size; mask++ {
		m := uint64(mask)
		c := 1.0
		for t := 0; t < n; t++ {
			if m&(uint64(1)<<t) != 0 {
				c *= base[t].card
			}
		}
		for i, op := range ops {
			if op.tes&m == op.tes {
				c *= sel[i]
			}
		}
		// Left outer joins preserve their left input: the result can never
		// be smaller than the preserved side's cardinality.
		for _, op := range ops {
			if op.typ == LeftOuter && op.tes&m == op.tes {
				if pc := card[int(op.left)]; pc > c {
					c = pc
				}
			}
		}
		card[mask] = c
	}
	return card
}
