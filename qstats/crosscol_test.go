package qstats_test

import (
	"math"
	"math/rand"
	"testing"

	"prescreen.local/ps-0fd6a74862/qstats"
)

// TestCrossColumnNullSafeComparison covers col1 IS [NOT] DISTINCT FROM col2
// through joint MCV exact equal-combination counting, including (NULL, NULL).
// The domain is small enough that the joint MCV covers every combination.
func TestCrossColumnNullSafeComparison(t *testing.T) {
	rng := rand.New(rand.NewSource(55))
	const n = 20_000
	rows := make([]qstats.Row, n)
	for i := range rows {
		if i%25 == 0 {
			rows[i] = qstats.Row{"x": nil, "y": nil}
			continue
		}
		xv := rng.Intn(20)
		yv := xv
		if rng.Float64() < 0.1 {
			yv = xv + 1
		}
		rows[i] = qstats.Row{"x": xv, "y": yv}
	}
	cat, err := qstats.BuildCatalog(rows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	j, ok := cat.Joint("x", "y")
	if !ok {
		t.Fatal("missing x/y joint stats")
	}
	if float64(j.MCV.Mass)/float64(j.N) < 0.999 {
		t.Fatalf("expected joint MCV to cover all combos, mass=%.3f", float64(j.MCV.Mass)/float64(j.N))
	}

	eqPred := qstats.ColNotDistinct("x", "y")
	trueEq := trueSelectivity(rows, eqPred)
	estEq := mustEstimate(t, cat, eqPred)
	if math.Abs(estEq-trueEq) > 0.005 {
		t.Errorf("ColNotDistinct: true=%.4f est=%.4f", trueEq, estEq)
	}

	neqPred := qstats.ColDistinct("x", "y")
	trueNeq := trueSelectivity(rows, neqPred)
	estNeq := mustEstimate(t, cat, neqPred)
	if math.Abs(estNeq-trueNeq) > 0.005 {
		t.Errorf("ColDistinct: true=%.4f est=%.4f", trueNeq, estNeq)
	}
	if math.Abs((estEq+estNeq)-1) > 1e-9 {
		t.Errorf("null-safe comparisons are not complements: %.6f + %.6f", estEq, estNeq)
	}
	t.Logf("cross-column NDF true=%.4f est=%.4f | DF true=%.4f est=%.4f", trueEq, estEq, trueNeq, estNeq)
}
