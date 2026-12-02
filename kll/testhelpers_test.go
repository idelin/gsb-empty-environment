package kll_test

import (
	"math"
	"math/rand"
	"sort"

	"prescreen.local/ps-7fb9487506/kll"
)

// streamKind selects a reproducible distribution for validation.
type streamKind int

const (
	streamUniform streamKind = iota
	streamSkew
	streamMultimodal
	streamNaN
)

// makeStream generates n deterministic values of the given kind. When
// keepNaN is set for streamNaN, NaN values are included (the sketch must
// ignore them); the returned clean slice contains only finite values.
func makeStream(kind streamKind, n int, seed int64) (values []float64, clean []float64) {
	rng := rand.New(rand.NewSource(seed))
	values = make([]float64, n)
	clean = make([]float64, 0, n)
	for i := 0; i < n; i++ {
		var x float64
		switch kind {
		case streamUniform:
			x = rng.Float64() * 1000
		case streamSkew: // log-normal, strongly right-skewed
			x = math.Exp(rng.NormFloat64() * 1.2)
		case streamMultimodal:
			mix := rng.Float64()
			switch {
			case mix < 0.25:
				x = -500 + rng.NormFloat64()*30
			case mix < 0.70:
				x = rng.NormFloat64() * 8
			case mix < 0.90:
				x = 400 + rng.NormFloat64()*60
			default:
				x = 1200 + rng.NormFloat64()*120
			}
		case streamNaN:
			x = rng.Float64() * 1000
			if rng.Float64() < 0.05 {
				x = math.NaN()
			}
		}
		values[i] = x
		if !math.IsNaN(x) {
			clean = append(clean, x)
		}
	}
	return values, clean
}

// sortedCopy returns a sorted copy of xs.
func sortedCopy(xs []float64) []float64 {
	out := append([]float64(nil), xs...)
	sort.Float64s(out)
	return out
}

// ksDistance is the Kolmogorov–Smirnov distance between the sketch CDF and
// the empirical CDF of sortedTruth, evaluated on a uniform grid of order
// statistics (grid points).
func ksDistance(sketch *kll.Sketch, sortedTruth []float64, grid int) float64 {
	n := len(sortedTruth)
	step := n / grid
	if step < 1 {
		step = 1
	}
	maxErr := 0.0
	for i := 0; i < n; i += step {
		x := sortedTruth[i]
		estimated := sketch.CDF(x)
		trueCDF := float64(i+1) / float64(n)
		if err := math.Abs(estimated - trueCDF); err > maxErr {
			maxErr = err
		}
	}
	return maxErr
}

// rankErrorAtTrueQuantile returns |CDF_hat(Q_true(phi)) - phi|.
func rankErrorAtTrueQuantile(sketch *kll.Sketch, sortedTruth []float64, phi float64) float64 {
	n := len(sortedTruth)
	index := int(phi * float64(n))
	if index >= n {
		index = n - 1
	}
	trueQuantile := sortedTruth[index]
	return math.Abs(sketch.CDF(trueQuantile) - phi)
}

// monotoneNonDecreasing reports whether xs is non-decreasing.
func monotoneNonDecreasing(xs []float64) bool {
	for i := 1; i < len(xs); i++ {
		if xs[i] < xs[i-1] {
			return false
		}
	}
	return true
}

// lcgRNG is a deterministic injectable RNG for tests.
type lcgRNG struct{ state uint64 }

func newLCGRNG(seed uint64) *lcgRNG { return &lcgRNG{state: seed} }

func (r *lcgRNG) Intn(n int) int {
	if n <= 0 {
		panic("lcgRNG: Intn requires n > 0")
	}
	r.state = r.state*6364136223846793005 + 1442695040888963407
	return int((r.state >> 33) % uint64(n))
}

// constantRNG always returns parity 0 (keep even positions).
type constantRNG struct{ calls int }

func (r *constantRNG) Intn(n int) int {
	r.calls++
	return 0
}
