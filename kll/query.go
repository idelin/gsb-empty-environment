package kll

import (
	"math"
	"sort"
)

// weightedValue is one retained representative with the mass it
// represents (2^level original observations).
type weightedValue struct {
	value  float64
	weight float64
}

// sortedView is the immutable-for-a-state weighted sample used by all
// queries. points are sorted by value; cumulative[i] is the total weight
// of points[0..i].
type sortedView struct {
	points     []weightedValue
	cumulative []float64
	total      float64
}

// view returns the cached sorted weighted view, rebuilding it after any
// Add/Merge. Rebuilding is O(m log m) where m = NumRetained, which is
// O(k) for the KLL schedule.
func (s *Sketch) view() *sortedView {
	if !s.dirty && s.viewCache != nil {
		return s.viewCache
	}

	size := 0
	for _, level := range s.levels {
		size += len(level)
	}
	points := make([]weightedValue, 0, size)
	for level, items := range s.levels {
		weight := math.Ldexp(1.0, level) // 2^level
		for _, value := range items {
			points = append(points, weightedValue{value: value, weight: weight})
		}
	}
	sort.Slice(points, func(i, j int) bool {
		return points[i].value < points[j].value
	})

	cumulative := make([]float64, len(points))
	var total float64
	for i, point := range points {
		total += point.weight
		cumulative[i] = total
	}

	s.viewCache = &sortedView{points: points, cumulative: cumulative, total: total}
	s.dirty = false
	return s.viewCache
}

// Rank returns the estimated number of accepted observations whose value
// is less than or equal to x, expressed in original-stream units (the
// weighted rank sum). It is monotone non-decreasing in x and lies in
// [0, Count] up to the small mass-rounding of odd compaction sizes.
//
// For the normalized percentile rank in [0,1] use CDF.
func (s *Sketch) Rank(x float64) float64 {
	if s.count == 0 {
		return 0
	}
	view := s.view()
	index := sort.Search(len(view.points), func(i int) bool {
		return view.points[i].value > x
	})
	if index == 0 {
		return 0
	}
	return view.cumulative[index-1]
}

// CDF returns the estimated cumulative distribution F(x) = P(X <= x) as a
// normalized rank in [0,1]. The exact Count maintained by the sketch is
// used as the denominator, so CDF agrees with the empirical distribution
// of the input stream up to the KLL rank error. CDF is monotone
// non-decreasing. For an empty sketch it returns NaN.
func (s *Sketch) CDF(x float64) float64 {
	if s.count == 0 {
		return math.NaN()
	}
	cdf := s.Rank(x) / float64(s.count)
	if cdf < 0 {
		cdf = 0
	} else if cdf > 1 {
		cdf = 1
	}
	return cdf
}

// Quantile returns the estimated value at normalized rank phi, where
// phi ∈ [0,1] (0.5 = P50/median, 0.95 = P95, 0.99 = P99). It is the
// weighted order statistic of the retained representatives: the first
// sorted point whose cumulative weight reaches phi*Count. Quantile is
// monotone non-decreasing in phi. phi is clamped to [0,1]; the endpoints
// return the exact Min/Max. For an empty sketch it returns NaN.
func (s *Sketch) Quantile(phi float64) float64 {
	if s.count == 0 {
		return math.NaN()
	}
	if phi <= 0 {
		return s.min
	}
	if phi >= 1 {
		return s.max
	}
	view := s.view()
	target := phi * float64(s.count)
	index := sort.Search(len(view.cumulative), func(i int) bool {
		return view.cumulative[i] >= target
	})
	if index >= len(view.points) {
		return view.points[len(view.points)-1].value
	}
	return view.points[index].value
}

// Quantiles evaluates Quantile for every phi in one sorted-view pass.
// The cached sorted weighted view is built once and reused; each phi is
// answered by binary search. The returned slice has the same order as
// phis; results are monotone non-decreasing whenever phis is.
func (s *Sketch) Quantiles(phis []float64) []float64 {
	results := make([]float64, len(phis))
	for i, phi := range phis {
		results[i] = s.Quantile(phi)
	}
	return results
}

// RankErrorBound returns a conservative normalized-rank error upper
// bound for a KLL sketch with parameter k. The KLL rank error scales as
// O(1/sqrt(k)); the constant 2 is a deliberately safe high-probability
// envelope covering the deterministic seeded compaction sequences used
// by this package's validation (empirical 99th-percentile constants for
// k≈200 are around 0.25-0.35, i.e. an observed KS error near 0.016).
//
// Tests and callers can use it as the theoretical acceptance envelope for
// CDF/Rank accuracy: max_x |CDF_hat(x) - F_exact(x)| should stay below
// RankErrorBound(k) on the validated streams.
func RankErrorBound(k int) float64 {
	if k < MinCapacity {
		k = MinCapacity
	}
	return 2.0 / math.Sqrt(float64(k))
}
