package theta_test

import (
	"math"
	"reflect"
	"sort"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

func TestConstructorCapacityAndValidation(t *testing.T) {
	s := theta.New(10)
	if s.LGK() != 10 || s.K() != 1024 {
		t.Fatalf("New(10): lgK=%d k=%d", s.LGK(), s.K())
	}
	if s.Theta() != 1 || !s.IsEmpty() || s.Count() != 0 || s.Estimate() != 0 {
		t.Fatal("fresh sketch must be empty with theta=1 and estimate 0")
	}
	if clamped := theta.New(-3); clamped.LGK() != theta.MinLGK || clamped.K() != 1 {
		t.Fatalf("negative lgK should clamp to MinLGK, got lgK=%d k=%d", clamped.LGK(), clamped.K())
	}
	if clamped := theta.New(99); clamped.LGK() != theta.MaxLGK {
		t.Fatalf("huge lgK should clamp to MaxLGK=%d, got %d", theta.MaxLGK, clamped.LGK())
	}
	if _, err := theta.NewChecked(theta.MaxLGK + 1); err == nil {
		t.Fatal("NewChecked should reject out-of-range lgK")
	}
	checked, err := theta.NewChecked(12, theta.WithSeed(123))
	if err != nil || checked.K() != 4096 || checked.Seed() != 123 {
		t.Fatalf("NewChecked failed: %v", err)
	}
}

func TestExactModeAndDeduplication(t *testing.T) {
	elems := []string{"alice", "bob", "carol", "dave", "erin"}
	s := theta.New(4, theta.WithSeed(theta.DefaultSeed)) // k = 16 > 5
	for _, e := range elems {
		if err := s.Update(e); err != nil {
			t.Fatal(err)
		}
	}
	// Repeated elements must not change anything.
	for rep := 0; rep < 50; rep++ {
		for _, e := range elems {
			s.UpdateString(e)
		}
	}

	if s.Count() != len(elems) {
		t.Fatalf("Count = %d, want %d", s.Count(), len(elems))
	}
	if s.Theta() != 1.0 {
		t.Fatalf("Theta = %v, want 1 in exact mode", s.Theta())
	}
	if s.Estimate() != float64(len(elems)) {
		t.Fatalf("Estimate = %v, want exact %d", s.Estimate(), len(elems))
	}
	if s.UnbiasedEstimate() != float64(len(elems)) {
		t.Fatalf("UnbiasedEstimate = %v, want exact %d", s.UnbiasedEstimate(), len(elems))
	}

	want := make([]uint64, 0, len(elems))
	for _, e := range elems {
		want = append(want, theta.HashString(e, theta.DefaultSeed))
	}
	sort.Slice(want, func(i, j int) bool { return want[i] < want[j] })
	if got := s.Entries(); !reflect.DeepEqual(got, want) {
		t.Fatalf("retained entries do not equal the expected hashes\n got=%v\nwant=%v", got, want)
	}
}

func TestUpdateSupportedTypesAndError(t *testing.T) {
	s := theta.New(6) // k = 64, all 15 distinct encodings are retained
	mustUpdate := func(v any) {
		t.Helper()
		if err := s.Update(v); err != nil {
			t.Fatalf("Update(%T): %v", v, err)
		}
	}
	mustUpdate("x")
	mustUpdate([]byte("y"))
	mustUpdate([]rune{'z'})
	mustUpdate(int(-1))
	mustUpdate(int8(2))
	mustUpdate(int16(3))
	mustUpdate(int32(4))
	mustUpdate(int64(5))
	mustUpdate(uint(6))
	mustUpdate(uint8(7))
	mustUpdate(uint16(8))
	mustUpdate(uint32(9))
	mustUpdate(uint64(10))
	mustUpdate(float32(1.5))
	mustUpdate(float64(2.5))
	if err := s.Update(struct{}{}); err == nil {
		t.Fatal("Update of an unsupported type must return an error")
	}
	if s.Count() != 15 { // 3 string/bytes/rune + 10 integer widths + 2 floats
		t.Fatalf("Count = %d, want 15", s.Count())
	}
}

// TestKMVMaintenanceWithCraftedHashes drives the raw hash maintenance with
// deterministic values so every trim/eviction/boundary rule is exact.
func TestKMVMaintenanceWithCraftedHashes(t *testing.T) {
	s := theta.New(2) // k = 4
	for _, h := range []uint64{100, 200, 300, 400} {
		s.UpdateHash(h)
	}
	if s.Theta() != 1.0 || s.Count() != 4 {
		t.Fatalf("at exactly k distinct values sketch must stay exact: theta=%v count=%d",
			s.Theta(), s.Count())
	}

	s.UpdateHash(100) // retained duplicate: no-op
	s.UpdateHash(50)  // 5th distinct: trim to the 4 smallest {50,100,200,300}
	want := []uint64{50, 100, 200, 300}
	if got := s.Entries(); !reflect.DeepEqual(got, want) {
		t.Fatalf("after overflow entries = %v, want %v", got, want)
	}
	if s.Theta() != theta.Unit(300) {
		t.Fatalf("theta = %v, want Unit(300) = %v", s.Theta(), theta.Unit(300))
	}

	s.UpdateHash(350) // above cutoff 300: rejected
	if got := s.Entries(); !reflect.DeepEqual(got, want) {
		t.Fatalf("out-of-domain hash changed entries: %v", got)
	}
	s.UpdateHash(250) // replaces cutoff 300 -> {50,100,200,250}
	want = []uint64{50, 100, 200, 250}
	if got := s.Entries(); !reflect.DeepEqual(got, want) {
		t.Fatalf("after replacement entries = %v, want %v", got, want)
	}
	if s.Theta() != theta.Unit(250) {
		t.Fatalf("theta = %v, want Unit(250)", s.Theta())
	}

	s.UpdateHash(250) // boundary duplicate
	s.UpdateHash(249) // shrinks cutoff again
	want = []uint64{50, 100, 200, 249}
	if got := s.Entries(); !reflect.DeepEqual(got, want) {
		t.Fatalf("final entries = %v, want %v", got, want)
	}
}

func TestThetaConvergenceScaleAndMonotonicShrink(t *testing.T) {
	const lgK = 8
	k := 1 << lgK

	small := theta.New(lgK)
	for i := 0; i < 20_000; i++ {
		small.UpdateUint64(uint64(i))
	}
	large := theta.New(lgK)
	for i := 0; i < 200_000; i++ {
		large.UpdateUint64(uint64(i))
	}

	if small.Count() != k || large.Count() != k {
		t.Fatalf("converged sketches must retain exactly k=%d hashes: %d / %d",
			k, small.Count(), large.Count())
	}
	if !(small.Theta() > 0 && small.Theta() < 1) {
		t.Fatalf("small theta = %v", small.Theta())
	}
	if large.Theta() >= small.Theta() {
		t.Fatalf("theta must shrink as n grows on a prefix stream: small=%v large=%v",
			small.Theta(), large.Theta())
	}

	// theta ~= k/(n+1) for the k-th order statistic of n uniform hashes.
	wantThetaSmall := float64(k) / 20_000.0
	if rel := math.Abs(small.Theta()-wantThetaSmall) / wantThetaSmall; rel > 0.25 {
		t.Errorf("small theta %.5f deviates %.1f%% from k/n %.5f", small.Theta(), rel*100, wantThetaSmall)
	}
	wantThetaLarge := float64(k) / 200_000.0
	if rel := math.Abs(large.Theta()-wantThetaLarge) / wantThetaLarge; rel > 0.25 {
		t.Errorf("large theta %.6f deviates %.1f%% from k/n %.6f", large.Theta(), rel*100, wantThetaLarge)
	}

	for _, tc := range []struct {
		name string
		s    *theta.Sketch
		n    float64
	}{
		{"small", small, 20_000},
		{"large", large, 200_000},
	} {
		name, s, n := tc.name, tc.s, tc.n
		est := s.Estimate()
		relErr := math.Abs(est-n) / n
		if relErr > 0.15 {
			t.Errorf("%s Estimate=%.0f true=%.0f relErr=%.3f", name, est, n, relErr)
		}
		if !s.Contains(n, 3) {
			lo, hi := s.ConfidenceInterval(3)
			t.Errorf("%s true n=%.0f outside 3-sigma interval [%.0f, %.0f] est=%.0f rse=%.4f",
				name, n, lo, hi, est, s.RSE())
		}
		t.Logf("%s: theta=%.6f est=%.0f relErr=%.3f rse=%.4f bounds2=[%.0f,%.0f]",
			name, s.Theta(), est, relErr, s.RSE(), s.LowerBound(2), s.UpperBound(2))
	}
}

func TestCloneIsDeep(t *testing.T) {
	s := theta.New(4)
	for i := 0; i < 10; i++ {
		s.UpdateUint64(uint64(i))
	}
	c := s.Clone()
	if !reflect.DeepEqual(c.Entries(), s.Entries()) {
		t.Fatal("clone entries differ")
	}
	c.UpdateString("new-element")
	if c.Count() != s.Count()+1 {
		t.Fatal("clone must be independent")
	}
	if s.Count() != 10 {
		t.Fatal("mutating clone changed original")
	}
}
