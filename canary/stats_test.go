package canary

import (
	"math"
	"math/rand"
	"testing"
)

func approxEq(t *testing.T, name string, got, want, tol float64) {
	t.Helper()
	if math.Abs(got-want) > tol {
		t.Fatalf("%s = %.8f, want %.8f (tol %.1e)", name, got, want, tol)
	}
}

// Hand-computed Mann-Whitney values for a heavily tied sample:
// baseline [10,10,20], canary [20,30,30].
func TestMannWhitneyTieCorrectionPrecision(t *testing.T) {
	baseline := []float64{10, 10, 20}
	canary := []float64{20, 30, 30}

	res := MannWhitneyUTest(baseline, canary, false)
	if res.Exact {
		t.Fatalf("expected normal approximation for pooled N=6 with exact=false")
	}
	approxEq(t, "UCanary", res.UCanary, 8.5, 1e-12)
	approxEq(t, "UBaseline", res.UBaseline, 0.5, 1e-12)
	approxEq(t, "mean", res.Mean, 4.5, 1e-12)
	// Three tie groups of size 2: sum(t^3-t)=18, N^3-N=210.
	approxEq(t, "tie factor", res.TieFactor, 1.0-18.0/210.0, 1e-12)
	approxEq(t, "variance", res.Std*res.Std, 4.8, 1e-12)
	approxEq(t, "z", res.Z, 4.0/math.Sqrt(4.8), 1e-9)
	approxEq(t, "p", res.P, 1.0-normalCDF(4.0/math.Sqrt(4.8)), 1e-12)

	// Exact enumeration over average ranks (scaled by 2): only 2 of the
	// C(6,3)=20 label assignments reach the observed canary rank sum.
	exact := MannWhitneyUTest(baseline, canary, true)
	if !exact.Exact {
		t.Fatalf("expected exact result for small pooled sample")
	}
	approxEq(t, "exact p", exact.P, 2.0/20.0, 1e-12)
}

func TestMannWhitneyExactNoTies(t *testing.T) {
	// Fully separated samples: only one of C(10,5)=252 assignments is as
	// extreme as the observed one.
	baseline := []float64{1, 2, 3, 4, 5}
	canary := []float64{6, 7, 8, 9, 10}
	res := MannWhitneyUTest(baseline, canary, true)
	if !res.Exact {
		t.Fatalf("expected exact enumeration")
	}
	approxEq(t, "U", res.UCanary, 25, 1e-12)
	approxEq(t, "exact p", res.P, 1.0/252.0, 1e-12)
}

func TestMannWhitneyFullyDegenerate(t *testing.T) {
	// All observations identical: zero variance must yield p=1 instead of
	// NaN/Inf, so identical distributions are never killed.
	baseline := []float64{7, 7, 7, 7, 7}
	canary := []float64{7, 7, 7, 7, 7}
	res := MannWhitneyUTest(baseline, canary, false)
	if math.IsNaN(res.P) || math.IsInf(res.P, 0) {
		t.Fatalf("degenerate sample produced non-finite p=%v", res.P)
	}
	approxEq(t, "degenerate p", res.P, 1.0, 1e-12)
	approxEq(t, "degenerate z", res.Z, 0, 1e-12)
}

func drawNormal(r *rand.Rand, n int, mean, sd float64) []float64 {
	out := make([]float64, n)
	for i := range out {
		out[i] = r.NormFloat64()*sd + mean
	}
	return out
}

// Same distribution must not be flagged: over many deterministic trials
// the empirical rejection rate stays near the nominal alpha level.
func TestMannWhitneySameDistributionNoFalseKill(t *testing.T) {
	const trials = 40
	const alpha = 0.05
	rejected := 0
	for seed := int64(1); seed <= trials; seed++ {
		r := rand.New(rand.NewSource(seed))
		baseline := drawNormal(r, 50, 100, 10)
		canary := drawNormal(r, 50, 100, 10)
		res := MannWhitneyUTest(baseline, canary, false)
		if res.P <= alpha {
			rejected++
		}
	}
	rate := float64(rejected) / trials
	if rate > 0.15 {
		t.Fatalf("false-kill rate %.2f exceeds tolerance under H0", rate)
	}
}

// A small injected latency regression must be intercepted with good power.
func TestMannWhitneySmallDegradationCaught(t *testing.T) {
	const trials = 30
	const alpha = 0.05
	caught := 0
	for seed := int64(100); seed < 100+trials; seed++ {
		r := rand.New(rand.NewSource(seed))
		baseline := drawNormal(r, 80, 100, 10)
		canary := drawNormal(r, 80, 104, 10) // 0.4 sigma shift
		res := MannWhitneyUTest(baseline, canary, false)
		if res.P <= alpha {
			caught++
		}
	}
	rate := float64(caught) / trials
	if rate < 0.6 {
		t.Fatalf("detection power %.2f below expectation for 0.4-sigma shift", rate)
	}
}

func TestTwoProportionZTest(t *testing.T) {
	// 5/100 vs 15/100: pooled p=0.1, z=0.1/sqrt(0.1*0.9*0.02).
	res := TwoProportionZTest(5, 100, 15, 100)
	wantZ := 0.1 / math.Sqrt(0.1*0.9*0.02)
	approxEq(t, "z", res.Z, wantZ, 1e-12)
	approxEq(t, "p", res.P, 1-normalCDF(wantZ), 1e-12)
	if res.P >= 0.05 {
		t.Fatalf("expected significant error-rate increase, p=%g", res.P)
	}

	// Identical extreme rates: zero standard error must give p=1.
	flat := TwoProportionZTest(100, 100, 100, 100)
	approxEq(t, "flat p", flat.P, 1.0, 1e-12)

	equal := TwoProportionZTest(10, 100, 10, 100)
	approxEq(t, "equal-rate z", equal.Z, 0, 1e-12)
	approxEq(t, "equal-rate p", equal.P, 0.5, 1e-12)
}

func TestExactProportionUpperTail(t *testing.T) {
	// 0/4 vs 2/4: P(X>=2) = C(2,2)C(6,2)/C(8,4) = 15/70.
	res := ExactProportionUpperTail(0, 4, 2, 4)
	if !res.Exact {
		t.Fatalf("expected exact flag")
	}
	approxEq(t, "hypergeometric tail", res.P, 15.0/70.0, 1e-12)

	// No errors anywhere: tail must be exactly 1.
	clean := ExactProportionUpperTail(0, 50, 0, 50)
	approxEq(t, "clean tail", clean.P, 1.0, 1e-12)

	// Canary not worse: tail equals 1 (observed x=0 covers everything).
	notWorse := ExactProportionUpperTail(3, 10, 0, 10)
	approxEq(t, "not-worse tail", notWorse.P, 1.0, 1e-12)
}

func TestExactMWUFallbackForLargeSamples(t *testing.T) {
	r := rand.New(rand.NewSource(7))
	baseline := drawNormal(r, 20, 50, 5)
	canary := drawNormal(r, 20, 52, 5)
	res := MannWhitneyUTest(baseline, canary, true)
	if res.Exact {
		t.Fatalf("pooled N=40 must use the normal approximation")
	}
	if math.IsNaN(res.P) {
		t.Fatalf("approximation produced NaN")
	}
}
