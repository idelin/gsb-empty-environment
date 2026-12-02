package qstats_test

import (
	"fmt"
	"math"
	"testing"

	"prescreen.local/ps-0fd6a74862/qstats"
)

func TestSkewSingleColumnEstimates(t *testing.T) {
	rows := skewRows(120_000)
	cat, err := qstats.BuildCatalog(rows, qstats.DefaultConfig())
	if err != nil {
		t.Fatal(err)
	}
	uidCS, ok := cat.Column("uid")
	if !ok {
		t.Fatal("uid column missing")
	}
	if err := uidCS.Validate(); err != nil {
		t.Fatal(err)
	}
	chCS, _ := cat.Column("channel")
	if err := chCS.Validate(); err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name  string
		p     *qstats.Pred
		tol   float64
		exact bool
	}{
		{"uid=0 hot MCV", qstats.Eq("uid", 0), 0, true},
		{"uid=1 MCV", qstats.Eq("uid", 1), 0, true},
		{"uid=500 tail", qstats.Eq("uid", 500), 0.002, false},
		{"uid<10", qstats.Lt("uid", 10), 0.005, false},
		{"uid<=100", qstats.Le("uid", 100), 0.005, false},
		{"uid between 100,400", qstats.Between("uid", 100, 400), 0.005, false},
		{"uid>1500", qstats.Gt("uid", 1500), 0.005, false},
		{"uid>=1900", qstats.Ge("uid", 1900), 0.005, false},
		{"uid IN (0,1,2,3)", qstats.In("uid", 0, 1, 2, 3), 0, true},
		{"channel=web", qstats.Eq("channel", "web"), 0, true},
		{"channel IN web,app", qstats.In("channel", "web", "app"), 0, true},
		{"channel<>other", qstats.Ne("channel", "other"), 0.002, false},
		{"amount between 400,600", qstats.Between("amount", 400.0, 600.0), 0.01, false},
		{"amount>700", qstats.Gt("amount", 700.0), 0.01, false},
		{"channel NDF web", qstats.NotDistinctFrom("channel", "web"), 0, true},
		{"channel DF other", qstats.DistinctFrom("channel", "other"), 0.002, false},
	}
	for _, tc := range cases {
		trueS := trueSelectivity(rows, tc.p)
		est := mustEstimate(t, cat, tc.p)
		if est < 0 || est > 1 {
			t.Errorf("%s: illegal selectivity %v", tc.name, est)
			continue
		}
		d := math.Abs(est - trueS)
		if tc.exact {
			if d > 1e-12 {
				t.Errorf("%s: MCV exact hit mismatch true=%.10f est=%.10f", tc.name, trueS, est)
			}
		} else if d > tc.tol {
			t.Errorf("%s: error %.4f exceeds tol %.3f (true=%.4f est=%.4f)", tc.name, d, tc.tol, trueS, est)
		}
		t.Logf("%-38s true=%.4f est=%.4f err=%.4f", tc.name, trueS, est, d)
	}
}

func TestPostMCVHistogramInterpolation(t *testing.T) {
	rows := tailUniformRows()
	cat, err := qstats.BuildCatalog(rows, qstats.Config{MCVSize: 1, HistBuckets: 32})
	if err != nil {
		t.Fatal(err)
	}
	cs, ok := cat.Column("k")
	if !ok {
		t.Fatal("k missing")
	}
	if err := cs.Validate(); err != nil {
		t.Fatal(err)
	}
	if cs.MCV.Mass != 4000 {
		t.Fatalf("MCV mass=%d want 4000", cs.MCV.Mass)
	}
	if cs.Hist.Total != 6000 {
		t.Fatalf("hist total=%d want 6000", cs.Hist.Total)
	}
	if len(cs.Hist.Buckets) == 0 {
		t.Fatal("expected histogram buckets after MCV removal")
	}

	cases := []struct {
		name string
		p    *qstats.Pred
		want float64
		tol  float64
	}{
		{"hot MCV equality exact", qstats.Eq("k", 0), 0.4, 1e-12},
		{"non-MCV point density", qstats.Eq("k", 50), 0.006, 0.0015},
		{"range inside tail", qstats.Between("k", 1, 50), 0.30, 0.02},
		{"LE includes hot MCV + half tail", qstats.Le("k", 50), 0.70, 0.02},
		{"strict LT integer shift", qstats.Lt("k", 51), 0.70, 0.02},
		{"upper tail GT", qstats.Gt("k", 90), 0.06, 0.01},
		{"wide range nearly all", qstats.Between("k", 1, 100), 0.60, 0.005},
		{"single-point BETWEEN equals eq", qstats.Between("k", 42, 42), 0.006, 0.002},
	}
	for _, tc := range cases {
		est := mustEstimate(t, cat, tc.p)
		if !approxEqual(est, tc.want, tc.tol) {
			t.Errorf("%s: est=%.4f want~%.4f tol=%.3f", tc.name, est, tc.want, tc.tol)
		}
	}

	for x := 1; x <= 100; x += 7 {
		p := qstats.Le("k", x)
		want := trueSelectivity(rows, p)
		got := mustEstimate(t, cat, p)
		if math.Abs(got-want) > 0.02 {
			t.Errorf("Le(k,%d): got %.4f true %.4f", x, got, want)
		}
	}
}

func TestNullRatioAndHLLNDV(t *testing.T) {
	rows := make([]qstats.Row, 100_000)
	distinct := 0
	for i := range rows {
		if i < 30_000 {
			rows[i] = qstats.Row{"u": nil}
		} else {
			rows[i] = qstats.Row{"u": fmt.Sprintf("user_%06d", distinct)}
			distinct++
		}
	}
	cs := qstats.BuildColumn("u", columnValues(rows, "u"))
	if err := cs.Validate(); err != nil {
		t.Fatal(err)
	}
	if math.Abs(cs.NullFraction-0.3) > 0.01 {
		t.Fatalf("null fraction %.4f off 0.3", cs.NullFraction)
	}
	if cs.NullCount != 30_000 {
		t.Fatalf("NullCount=%d want 30000", cs.NullCount)
	}
	rel := math.Abs(float64(int64(cs.NDV)-int64(distinct))) / float64(distinct)
	if rel > 0.04 {
		t.Fatalf("HLL NDV=%d true=%d rel err %.3f", cs.NDV, distinct, rel)
	}
	t.Logf("nullFrac=%.4f HLL NDV=%d true=%d rel=%.4f", cs.NullFraction, cs.NDV, distinct, rel)

	cat := qstats.NewCatalog()
	cat.AddColumn(cs)
	if s := mustEstimate(t, cat, qstats.IsNull("u")); math.Abs(s-cs.NullFraction) > 1e-12 {
		t.Fatalf("IS NULL selectivity %.6f != null fraction %.6f", s, cs.NullFraction)
	}
	if s := mustEstimate(t, cat, qstats.IsNotNull("u")); math.Abs(s-(1-cs.NullFraction)) > 1e-12 {
		t.Fatalf("IS NOT NULL selectivity %.6f", s)
	}
	if s := mustEstimate(t, cat, qstats.NotDistinctFrom("u", nil)); math.Abs(s-cs.NullFraction) > 1e-12 {
		t.Fatalf("IS NOT DISTINCT FROM NULL should equal IS NULL, got %.6f", s)
	}
}

func columnValues(rows []qstats.Row, name string) []any {
	out := make([]any, len(rows))
	for i, r := range rows {
		out[i] = r[name]
	}
	return out
}
