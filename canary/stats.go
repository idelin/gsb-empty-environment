package canary

import (
	"math"
	"sort"
)

// exactMWUMaxN bounds the exact Mann-Whitney enumeration: at N=30 the
// largest combination C(30,15) still fits in uint64 and the rank-sum
// dynamic program stays tiny.
const exactMWUMaxN = 30

// MWUResult is the outcome of a one-sided Mann-Whitney U test where the
// alternative is that the canary distribution is stochastically larger
// (i.e. latency has degraded).
type MWUResult struct {
	// UCanary is the U statistic of the canary sample.
	UCanary float64
	// UBaseline is the complementary U statistic (U1 + U2 = n1*n2).
	UBaseline float64
	N1        int
	N2        int
	// Mean and Std are the null moments after tie correction.
	Mean float64
	Std  float64
	// TieFactor is the variance multiplier 1 - sum(t^3-t)/(N^3-N).
	TieFactor float64
	// Z is the standardized statistic (no continuity correction).
	Z float64
	// P is the one-sided upper-tail p-value.
	P float64
	// Exact indicates that P comes from rank-sum enumeration rather than
	// the normal approximation.
	Exact bool
}

// rankItem carries one observation through average-rank assignment.
type rankItem struct {
	value float64
	group Group
}

// averageRanks returns, for each sorted item, its 1-based average rank
// (ties share the mean of their positions) and the per-tie-group sizes.
func averageRanks(items []rankItem) (ranks []float64, tieSizes []int) {
	sort.SliceStable(items, func(i, j int) bool { return items[i].value < items[j].value })
	ranks = make([]float64, len(items))
	for i := 0; i < len(items); {
		j := i + 1
		for j < len(items) && items[j].value == items[i].value {
			j++
		}
		// Positions i+1 .. j share the average rank (i+1+j)/2.
		avg := float64(i+1+j) / 2.0
		for k := i; k < j; k++ {
			ranks[k] = avg
		}
		if j-i > 1 {
			tieSizes = append(tieSizes, j-i)
		}
		i = j
	}
	return ranks, tieSizes
}

// normalCDF is the standard normal cumulative distribution function.
func normalCDF(z float64) float64 { return 0.5 * math.Erfc(-z/math.Sqrt2) }

// exactMannWhitneyP computes the exact one-sided p-value by enumerating
// canary label assignments over the pooled ordered sample with a rank-sum
// dynamic program. Ranks are scaled by 2 because average ranks are always
// integral or half-integral. It returns (p, true); the boolean is false
// only when a uint64 count would overflow, in which case callers fall
// back to the normal approximation.
func exactMannWhitneyP(ranks []float64, canaryFlags []bool, n2 int) (float64, bool) {
	n := len(ranks)
	scaled := make([]int, n)
	observedScaledSum := 0
	for i, r := range ranks {
		scaled[i] = int(math.Round(2 * r))
		if canaryFlags[i] {
			observedScaledSum += scaled[i]
		}
	}
	maxSum := n * (n + 1) // scaled sum of ranks 1..N equals N(N+1).

	// dp[k][s] = ways to assign k canary labels with scaled rank sum s.
	dp := make([][]uint64, n2+1)
	for k := range dp {
		dp[k] = make([]uint64, maxSum+1)
	}
	dp[0][0] = 1
	for _, r := range scaled {
		// Iterate backwards over k and s so each item is used once.
		for k := n2; k >= 1; k-- {
			for s := maxSum; s >= r; s-- {
				add := dp[k-1][s-r]
				if math.MaxUint64-dp[k][s] < add {
					return 0, false
				}
				dp[k][s] += add
			}
		}
	}

	var tail, total uint64
	for s := 0; s <= maxSum; s++ {
		cnt := dp[n2][s]
		total += cnt
		if s >= observedScaledSum {
			tail += cnt
		}
	}
	if total == 0 {
		return 1, true
	}
	return float64(tail) / float64(total), true
}

// MannWhitneyUTest performs a one-sided Mann-Whitney U test.
//
// H0: the two samples share a distribution. H1: canary is stochastically
// larger than baseline (latency regression). Ties receive average ranks
// and the normal-approximation variance applies the standard tie
// correction. When exact is true and the pooled size does not exceed
// exactMWUMaxN the p-value is computed by exact rank-sum enumeration
// (which handles ties natively); otherwise the corrected normal
// approximation is used.
func MannWhitneyUTest(baseline, canary []float64, exact bool) MWUResult {
	n1, n2 := len(baseline), len(canary)
	res := MWUResult{N1: n1, N2: n2}
	if n1 == 0 || n2 == 0 {
		// No comparison is possible; treat as inconclusive, never a pass
		// signal (the controller gates on sample counts separately).
		res.P = math.NaN()
		return res
	}

	items := make([]rankItem, 0, n1+n2)
	for _, v := range baseline {
		items = append(items, rankItem{v, Baseline})
	}
	for _, v := range canary {
		items = append(items, rankItem{v, Canary})
	}
	ranks, tieSizes := averageRanks(items)

	var rankSumCanary float64
	canaryFlags := make([]bool, len(items))
	for i, it := range items {
		if it.group == Canary {
			rankSumCanary += ranks[i]
			canaryFlags[i] = true
		}
	}

	n := n1 + n2
	uCanary := rankSumCanary - float64(n2*(n2+1))/2.0
	uBaseline := float64(n1*n2) - uCanary
	res.UCanary, res.UBaseline = uCanary, uBaseline

	mean := float64(n1*n2) / 2.0
	tieSum := 0.0
	for _, t := range tieSizes {
		tieSum += float64(t*t*t - t)
	}
	tieFactor := 1.0
	if n > 1 {
		tieFactor = 1 - tieSum/float64(n*n*n-n)
	}
	variance := float64(n1*n2) / 12.0 * (float64(n) + 1 - tieSum/float64(n*(n-1)))
	if n <= 1 {
		variance = 0
	}
	std := math.Sqrt(variance)
	res.Mean, res.Std, res.TieFactor = mean, std, tieFactor

	if exact && n <= exactMWUMaxN {
		if p, ok := exactMannWhitneyP(ranks, canaryFlags, n2); ok {
			res.Exact = true
			res.P = p
			if std > 0 {
				res.Z = (uCanary - mean) / std
			}
			return res
		}
	}

	res.Exact = false
	if std == 0 {
		// Fully degenerate samples (all values identical): no evidence
		// against H0 whatsoever.
		res.Z = 0
		res.P = 1
		return res
	}
	res.Z = (uCanary - mean) / std
	res.P = 1 - normalCDF(res.Z)
	return res
}

// ProportionResult is the outcome of a one-sided two-sample proportion
// test where H1 says the canary error rate is greater than baseline.
type ProportionResult struct {
	PBaseline float64
	PCanary   float64
	N1        int
	N2        int
	Errors1   int
	Errors2   int
	Z         float64
	P         float64
	Exact     bool
}

// TwoProportionZTest runs the pooled two-sample one-sided Z test.
func TwoProportionZTest(errors1, n1 int, errors2, n2 int) ProportionResult {
	res := ProportionResult{N1: n1, N2: n2, Errors1: errors1, Errors2: errors2}
	if n1 <= 0 || n2 <= 0 {
		res.P = math.NaN()
		return res
	}
	p1 := float64(errors1) / float64(n1)
	p2 := float64(errors2) / float64(n2)
	res.PBaseline, res.PCanary = p1, p2

	pooled := float64(errors1+errors2) / float64(n1+n2)
	se := math.Sqrt(pooled * (1 - pooled) * (1/float64(n1) + 1/float64(n2)))
	if se == 0 {
		// Both cohorts have identical extreme proportions; no difference.
		res.Z, res.P = 0, 1
		return res
	}
	res.Z = (p2 - p1) / se
	res.P = 1 - normalCDF(res.Z)
	return res
}

// logBinomial returns ln(C(n,k)) via lgamma so very large samples stay
// numerically stable without allocating big integers.
func logBinomial(n, k int) float64 {
	if k < 0 || k > n {
		return math.Inf(-1)
	}
	a, _ := math.Lgamma(float64(n) + 1)
	b, _ := math.Lgamma(float64(k) + 1)
	c, _ := math.Lgamma(float64(n-k) + 1)
	return a - b - c
}

// ExactProportionUpperTail performs the exact one-sided test for a higher
// canary error rate: it is the hypergeometric upper tail P(X >= errors2)
// where errors2 of n2 canary draws come from a pooled population of n1+n2
// containing errors1+errors2 failures (Fisher's exact test, greater).
func ExactProportionUpperTail(errors1, n1 int, errors2, n2 int) ProportionResult {
	res := TwoProportionZTest(errors1, n1, errors2, n2)
	res.Exact = true
	if n1 <= 0 || n2 <= 0 {
		return res
	}
	n := n1 + n2
	k := errors1 + errors2
	upper := k
	if n2 < upper {
		upper = n2
	}
	logTotal := logBinomial(n, n2)
	tail := 0.0
	for x := errors2; x <= upper; x++ {
		logProb := logBinomial(k, x) + logBinomial(n-k, n2-x) - logTotal
		tail += math.Exp(logProb)
	}
	// Guard against summation rounding producing p-values outside [0,1].
	if tail > 1 {
		tail = 1
	}
	res.P = tail
	return res
}
