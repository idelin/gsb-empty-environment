package specdecode

import (
	"errors"
	"fmt"
	"math"
)

const eps = 1e-12

// RNG is the injectable randomness source. Implementations must be safe for
// deterministic replay in tests; math/rand.Rand satisfies this interface.
type RNG interface {
	// Float64 returns a pseudo-random number in [0.0, 1.0).
	Float64() float64
}

// Normalize scales the non-negative weights into a probability distribution.
// The input slice is not modified; a new slice is returned.
func Normalize(weights []float64) ([]float64, error) {
	if len(weights) == 0 {
		return nil, errors.New("specdecode: cannot normalize an empty distribution")
	}
	sum := 0.0
	for i, w := range weights {
		if math.IsNaN(w) || math.IsInf(w, 0) || w < 0 {
			return nil, fmt.Errorf("specdecode: weight %d is not a finite non-negative number: %v", i, w)
		}
		sum += w
	}
	if sum <= eps {
		return nil, errors.New("specdecode: distribution has zero total mass")
	}
	out := make([]float64, len(weights))
	for i, w := range weights {
		out[i] = w / sum
	}
	return out, nil
}

// checkDistribution validates that dist is a finite probability vector whose
// entries sum to one within tol.
func checkDistribution(dist []float64, tol float64) error {
	if len(dist) == 0 {
		return errors.New("specdecode: empty distribution")
	}
	sum := 0.0
	for i, p := range dist {
		if math.IsNaN(p) || math.IsInf(p, 0) {
			return fmt.Errorf("specdecode: probability %d is not finite: %v", i, p)
		}
		if p < -tol {
			return fmt.Errorf("specdecode: probability %d is negative: %v", i, p)
		}
		sum += p
	}
	if math.Abs(sum-1.0) > tol {
		return fmt.Errorf("specdecode: distribution masses sum to %v, want 1.0", sum)
	}
	return nil
}

// ArgMax returns the smallest index holding the maximum value (deterministic
// tie-breaking), matching greedy decoding semantics.
func ArgMax(dist []float64) (int, error) {
	if len(dist) == 0 {
		return 0, errors.New("specdecode: ArgMax over empty distribution")
	}
	best := 0
	for i := 1; i < len(dist); i++ {
		if dist[i] > dist[best] {
			best = i
		}
	}
	return best, nil
}

// Softmax applies a temperature-scaled softmax to logits.
//
// T == 0 selects greedy mode and returns a one-hot distribution on the smallest
// argmax index. T > 0 applies exp((logit - max) / T) followed by normalization.
func Softmax(logits []float64, temperature float64) ([]float64, error) {
	if len(logits) == 0 {
		return nil, errors.New("specdecode: Softmax over empty logits")
	}
	if temperature < 0 {
		return nil, fmt.Errorf("specdecode: negative temperature %v", temperature)
	}
	if temperature == 0 {
		best, err := ArgMax(logits)
		if err != nil {
			return nil, err
		}
		out := make([]float64, len(logits))
		out[best] = 1
		return out, nil
	}
	maxLogit := math.Inf(-1)
	for _, z := range logits {
		if math.IsNaN(z) || math.IsInf(z, 1) {
			return nil, fmt.Errorf("specdecode: non-finite logit %v", z)
		}
		if z > maxLogit {
			maxLogit = z
		}
	}
	out := make([]float64, len(logits))
	sum := 0.0
	for i, z := range logits {
		out[i] = math.Exp((z - maxLogit) / temperature)
		sum += out[i]
	}
	for i := range out {
		out[i] /= sum
	}
	return out, nil
}

// SampleCategorical draws one token from a probability distribution. u is the
// uniform draw in [0, 1), making sampling fully deterministic when u is fixed.
func SampleCategorical(dist []float64, u float64) (int, error) {
	if err := checkDistribution(dist, 1e-6); err != nil {
		return 0, err
	}
	if u < 0 || u >= 1 {
		return 0, fmt.Errorf("specdecode: uniform draw %v outside [0,1)", u)
	}
	cum := 0.0
	for i, p := range dist {
		if p < 0 {
			p = 0
		}
		cum += p
		if u < cum {
			return i, nil
		}
	}
	// Defensive fallback against floating-point tail error.
	return len(dist) - 1, nil
}

// TVD returns the total variation distance
// 0.5 * sum_x |observed[x] - target[x]|.
func TVD(observed, target []float64) float64 {
	n := len(observed)
	if len(target) < n {
		n = len(target)
	}
	sum := 0.0
	for i := 0; i < n; i++ {
		sum += math.Abs(observed[i] - target[i])
	}
	return 0.5 * sum
}

// ChiSquare returns Pearson's chi-square statistic
// sum_b (count_b - n*p_b)^2 / (n*p_b) over bins with positive expected mass.
func ChiSquare(counts []int, target []float64, trials int) float64 {
	stat := 0.0
	for i, c := range counts {
		expected := float64(trials) * target[i]
		if expected <= 0 {
			if c != 0 {
				// Any observation in a zero-probability bin is unbounded evidence
				// against the target; encode it as a very large statistic.
				stat += float64(c) * float64(c)
			}
			continue
		}
		diff := float64(c) - expected
		stat += diff * diff / expected
	}
	return stat
}
