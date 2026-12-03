package theta_test

import (
	"math"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

func meanSD(xs []float64) (mean, sd float64) {
	if len(xs) == 0 {
		return 0, 0
	}
	var sum float64
	for _, x := range xs {
		sum += x
	}
	mean = sum / float64(len(xs))
	var acc float64
	for _, x := range xs {
		d := x - mean
		acc += d * d
	}
	sd = math.Sqrt(acc / float64(len(xs)-1))
	return mean, sd
}

// TestMonteCarloRSE is the requested Monte Carlo relative-standard-error
// validation: across many independent streams the empirical RSE of Estimate
// must track the KMV design RSE ~= 1/sqrt(k), the mean must be unbiased up to
// the finite-k correction, and the Gaussian confidence intervals must cover
// the true cardinality at the advertised rate.
func TestMonteCarloRSE(t *testing.T) {
	cases := []struct {
		name      string
		lgK       int
		n         int
		trials    int
		meanTol   float64
		rseLo     float64
		rseHi     float64
		cover2Min float64
		cover3Min float64
	}{
		{name: "k256/n50k", lgK: 8, n: 50_000, trials: 64, meanTol: 0.03, rseLo: 0.62, rseHi: 1.5, cover2Min: 0.80, cover3Min: 0.90},
		{name: "k1024/n200k", lgK: 10, n: 200_000, trials: 40, meanTol: 0.02, rseLo: 0.62, rseHi: 1.5, cover2Min: 0.80, cover3Min: 0.90},
	}

	for _, tc := range cases {
		k := 1 << tc.lgK
		estimates := make([]float64, 0, tc.trials)
		cover2, cover3 := 0, 0
		var sumRSE float64

		for trial := 0; trial < tc.trials; trial++ {
			seed := theta.DefaultSeed + uint64(trial*1_000_003+17)
			s := theta.New(tc.lgK, theta.WithSeed(seed))
			for i := 0; i < tc.n; i++ {
				s.UpdateUint64(uint64(i))
			}
			estimates = append(estimates, s.Estimate())
			sumRSE += s.RSE()
			if s.Contains(float64(tc.n), 2) {
				cover2++
			}
			if s.Contains(float64(tc.n), 3) {
				cover3++
			}
		}

		mean, sd := meanSD(estimates)
		empRSE := sd / mean
		theoryRSE := 1 / math.Sqrt(float64(k))
		adaptiveRSE := sumRSE / float64(tc.trials)
		bias := (mean - float64(tc.n)) / float64(tc.n)

		t.Logf("[%s] mean=%.0f true=%d bias=%+.2f%% empRSE=%.4f theory=%.4f adaptive=%.4f cover2=%d/%d (%.0f%%) cover3=%d/%d",
			tc.name, mean, tc.n, bias*100, empRSE, theoryRSE, adaptiveRSE,
			cover2, tc.trials, 100*float64(cover2)/float64(tc.trials),
			cover3, tc.trials)

		if math.Abs(bias) > tc.meanTol {
			t.Errorf("[%s] mean bias %.2f%% exceeds ±%.0f%%", tc.name, bias*100, tc.meanTol*100)
		}
		if empRSE < tc.rseLo*theoryRSE || empRSE > tc.rseHi*theoryRSE {
			t.Errorf("[%s] empirical RSE %.4f outside [%.2f, %.2f] * theory %.4f",
				tc.name, empRSE, tc.rseLo, tc.rseHi, theoryRSE)
		}
		if float64(cover2)/float64(tc.trials) < tc.cover2Min {
			t.Errorf("[%s] 2-sigma coverage %d/%d below %.0f%%", tc.name, cover2, tc.trials, tc.cover2Min*100)
		}
		if float64(cover3)/float64(tc.trials) < tc.cover3Min {
			t.Errorf("[%s] 3-sigma coverage %d/%d below %.0f%%", tc.name, cover3, tc.trials, tc.cover3Min*100)
		}
	}
}

// TestMonteCarloSetAlgebraNested runs independent large streams with a known
// controlled overlap and checks Union/Intersection/AnotB plus nested
// identities against exact cardinalities, aggregating over trials to keep the
// statistical margins tight but stable.
func TestMonteCarloSetAlgebraNested(t *testing.T) {
	const (
		lgK     = 10
		trials  = 24
		nA      = 200_000
		nB      = 200_000
		overlap = 50_000
	)
	wantUnion := float64(nA + nB - overlap) // 350_000
	wantInter := float64(overlap)           // 50_000
	wantAnotB := float64(nA - overlap)      // 150_000
	wantBnotA := float64(nB - overlap)      // 150_000
	wantA := float64(nA)                    // nested (I ∪ D) reconstructs A
	wantDU := wantAnotB                     // (A ∪ B) \ B == A \ B

	agg := map[string][]float64{
		"union":        nil,
		"intersection": nil,
		"aNotB":        nil,
		"bNotA":        nil,
		"reconstructA": nil,
		"unionMinusB":  nil,
		"unionInterA":  nil,
	}
	perTrialMaxRel := 0.0

	for trial := 0; trial < trials; trial++ {
		seed := theta.DefaultSeed + uint64(2_000_003*trial+11)
		A := theta.New(lgK, theta.WithSeed(seed))
		B := theta.New(lgK, theta.WithSeed(seed))

		for i := 0; i < nA; i++ {
			A.UpdateUint64(uint64(i))
		}
		offset := uint64(nA - overlap)
		for i := 0; i < nB; i++ {
			B.UpdateUint64(offset + uint64(i))
		}

		U := theta.Union(A, B)
		I := theta.Intersection(A, B)
		D := theta.AnotB(A, B)
		DB := theta.AnotB(B, A)
		RecA := theta.Union(I, D)
		DU := theta.AnotB(U, B)
		UI := theta.Intersection(U, A)

		values := map[string]float64{
			"union":        U.Estimate(),
			"intersection": I.Estimate(),
			"aNotB":        D.Estimate(),
			"bNotA":        DB.Estimate(),
			"reconstructA": RecA.Estimate(),
			"unionMinusB":  DU.Estimate(),
			"unionInterA":  UI.Estimate(),
		}
		wants := map[string]float64{
			"union": wantUnion, "intersection": wantInter,
			"aNotB": wantAnotB, "bNotA": wantBnotA,
			"reconstructA": wantA, "unionMinusB": wantDU,
			"unionInterA": wantA,
		}
		for name, v := range values {
			agg[name] = append(agg[name], v)
			if rel := math.Abs(v-wants[name]) / wants[name]; rel > perTrialMaxRel {
				perTrialMaxRel = rel
			}
		}
	}

	limits := map[string]float64{
		"union": 0.06, "intersection": 0.12, "aNotB": 0.08, "bNotA": 0.08,
		"reconstructA": 0.10, "unionMinusB": 0.10, "unionInterA": 0.08,
	}
	for name, xs := range agg {
		mean, sd := meanSD(xs)
		want := map[string]float64{
			"union": wantUnion, "intersection": wantInter,
			"aNotB": wantAnotB, "bNotA": wantBnotA,
			"reconstructA": wantA, "unionMinusB": wantDU,
			"unionInterA": wantA,
		}[name]
		relBias := math.Abs(mean-want) / want
		empRSE := sd / mean
		t.Logf("[setops] %-13s mean=%9.0f want=%9.0f bias=%+.2f%% empRSE=%.4f",
			name, mean, want, (mean-want)/want*100, empRSE)
		if relBias > limits[name] {
			t.Errorf("[setops] %s aggregate bias %.2f%% exceeds tolerance %.0f%%",
				name, relBias*100, limits[name]*100)
		}
		// Empirical RSE must stay in the same order as the k=1024 design
		// error (selective ops are noisier, so allow a factor of ~3).
		if empRSE > 0.12 {
			t.Errorf("[setops] %s empirical RSE %.4f unexpectedly high", name, empRSE)
		}
	}
	t.Logf("[setops] worst single-trial relative error across all expressions: %.1f%%",
		perTrialMaxRel*100)
}

// TestMonteCarloConfidenceCoverageSetOps checks that the adaptive intervals
// of intersection/difference results cover the exact op cardinalities most of
// the time even when retention counts are modest.
func TestMonteCarloConfidenceCoverageSetOps(t *testing.T) {
	const trials = 48
	const lgK = 9 // k=512 -> nominal RSE ~4.4%
	const n = 100_000
	const overlap = 20_000

	coveredI, coveredD := 0, 0
	for trial := 0; trial < trials; trial++ {
		seed := theta.DefaultSeed + uint64(3_000_003*trial+5)
		A := theta.New(lgK, theta.WithSeed(seed))
		B := theta.New(lgK, theta.WithSeed(seed))
		for i := 0; i < n; i++ {
			A.UpdateUint64(uint64(i))
		}
		offset := uint64(n - overlap)
		for i := 0; i < n; i++ {
			B.UpdateUint64(offset + uint64(i))
		}
		I := theta.Intersection(A, B)
		D := theta.AnotB(A, B)
		if I.Contains(float64(overlap), 2) {
			coveredI++
		}
		if D.Contains(float64(n-overlap), 2) {
			coveredD++
		}
	}
	t.Logf("[coverage] intersection 2σ coverage %d/%d, AnotB %d/%d",
		coveredI, trials, coveredD, trials)
	if float64(coveredI)/trials < 0.70 {
		t.Errorf("intersection interval coverage %d/%d below 70%%", coveredI, trials)
	}
	if float64(coveredD)/trials < 0.75 {
		t.Errorf("AnotB interval coverage %d/%d below 75%%", coveredD, trials)
	}
}
