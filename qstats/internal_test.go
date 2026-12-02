package qstats

import (
	"math"
	"math/rand"
	"testing"
)

func TestHLLAccuracy(t *testing.T) {
	h := NewDefaultHLL()
	const distinct = 100_000
	for i := 0; i < distinct; i++ {
		h.AddValue(i)
	}
	got := h.Count()
	rel := float64(int64(got)-int64(distinct)) / float64(distinct)
	if math.Abs(rel) > 0.03 {
		t.Fatalf("HLL NDV estimate %d for %d distinct (rel %.3f)", got, distinct, rel)
	}
	t.Logf("HLL NDV=%d true=%d rel=%.4f", got, distinct, rel)

	h2 := NewDefaultHLL()
	for i := 0; i < 10_000; i++ {
		h2.AddValue(i % 50)
	}
	if got := h2.Count(); got < 45 || got > 55 {
		t.Fatalf("HLL small cardinality estimate %d for 50 distinct", got)
	}
}

func TestLinearPositionExact(t *testing.T) {
	cases := []struct {
		lo, hi, x any
		want      float64
	}{
		{0, 100, 0, 0},
		{0, 100, 25, 0.25},
		{0, 100, 50, 0.5},
		{0, 100, 100, 1},
		{-10, 10, 0, 0.5},
		{0.0, 1.0, 0.25, 0.25},
		{"a", "c", "b", 0.5},
	}
	for _, tc := range cases {
		got := linearPosition(tc.lo, tc.hi, tc.x)
		if math.Abs(got-tc.want) > 1e-9 {
			t.Errorf("linearPosition(%v,%v,%v)=%.6f want %.6f", tc.lo, tc.hi, tc.x, got, tc.want)
		}
	}
	if got := linearPosition(0, 10, 15); got != 1 {
		t.Errorf("clamp upper: got %v", got)
	}
	if got := linearPosition(0, 10, -5); got != 0 {
		t.Errorf("clamp lower: got %v", got)
	}
}

func TestBucketInterpolationExact(t *testing.T) {
	b := &Bucket{Lo: 0, Hi: 100, Count: 100, NDV: 101, LoCount: 1, HiCount: 1}
	if got := b.intervalCount(Range{HasLo: true, Lo: 0, HasHi: true, Hi: 100}); got != 100 {
		t.Errorf("full coverage = %v want 100", got)
	}
	got := b.intervalCount(Range{HasLo: true, Lo: 25, HasHi: true, Hi: 75})
	if math.Abs(got-50) > 1e-9 {
		t.Errorf("partial overlap = %v want 50", got)
	}
	if got := b.intervalCount(Range{HasLo: true, Lo: 101, HasHi: true, Hi: 200}); got != 0 {
		t.Errorf("no overlap = %v want 0", got)
	}
	if got := b.intervalCount(Range{HasHi: true, Hi: -1}); got != 0 {
		t.Errorf("no overlap left = %v want 0", got)
	}
	got = b.intervalCount(Range{HasLo: true, Lo: 50, HasHi: true, Hi: 50})
	want := 100.0 / 101.0
	if math.Abs(got-want) > 1e-9 {
		t.Errorf("point density = %v want %v", got, want)
	}
}

func TestIntersectRanges(t *testing.T) {
	eff, ok := IntersectRanges([]Range{
		{HasLo: true, Lo: 10},
		{HasHi: true, Hi: 100},
		{HasLo: true, Lo: 20, LoOpen: true},
		{HasHi: true, Hi: 80},
	})
	if !ok {
		t.Fatal("expected non-empty intersection")
	}
	if eff.Lo != 20 || !eff.LoOpen || eff.Hi != 80 {
		t.Fatalf("unexpected intersection: %+v", eff)
	}
	if _, ok := IntersectRanges([]Range{
		{HasLo: true, Lo: 10, LoOpen: true},
		{HasHi: true, Hi: 10},
	}); ok {
		t.Fatal("open lower equal to closed upper must be empty")
	}
}

func TestFDPerfectAndIndependent(t *testing.T) {
	rows := [][]any{
		{"广州", "广东"}, {"深圳", "广东"}, {"杭州", "浙江"}, {"宁波", "浙江"}, {"成都", "四川"},
	}
	j, err := BuildJointStats([]string{"city", "province"}, rows, WithJointMCVSize(10))
	if err != nil {
		t.Fatal(err)
	}
	d, ok := j.FDDegree("city", "province")
	if !ok || d < 0.999 {
		t.Fatalf("perfect FD city->province = %.4f ok=%v", d, ok)
	}
	d2, _ := j.FDDegree("province", "city")
	if d2 >= 0.999 {
		t.Fatalf("province->city should not be perfect, got %.4f", d2)
	}

	rng := rand.New(rand.NewSource(2024))
	indRows := make([][]any, 20000)
	for i := range indRows {
		indRows[i] = []any{rng.Intn(20), rng.Intn(20)}
	}
	ji, err := BuildJointStats([]string{"x", "y"}, indRows, WithJointMCVSize(64))
	if err != nil {
		t.Fatal(err)
	}
	di := ji.DependencyDegree()
	if di > 0.25 {
		t.Fatalf("independent columns FD degree too high: %.4f", di)
	}
	t.Logf("independent FD degree=%.4f joint NDV=%d", di, ji.NDV)
}

func TestColumnPartitionInvariant(t *testing.T) {
	b := NewColumnBuilder("k", WithMCVSize(3))
	vals := []any{"a", "a", "a", "b", "b", "c", "d", nil, nil}
	b.AddAll(vals)
	cs := b.Finish()
	if err := cs.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
	if cs.N != 9 || cs.NullCount != 2 {
		t.Fatalf("N=%d null=%d", cs.N, cs.NullCount)
	}
	if cs.MCV.Mass != 6 {
		t.Fatalf("MCV mass=%d want 6 (a=3,b=2,c=1)", cs.MCV.Mass)
	}
	if cs.Hist.Total != 1 {
		t.Fatalf("hist total=%d want 1 (d)", cs.Hist.Total)
	}
	if cs.NullFraction != 2.0/9.0 {
		t.Fatalf("null fraction=%v", cs.NullFraction)
	}
}

func TestCanonKeyNumericNormalization(t *testing.T) {
	if canonKey(1) != canonKey(int64(1)) {
		t.Fatal("integer widths should share canonical key")
	}
	if canonKey(1) == canonKey("1") {
		t.Fatal("numeric and string keys must differ")
	}
	if !valuesEqual(int32(5), float64(5)) {
		t.Fatal("cross-type numeric equality should hold")
	}
}
