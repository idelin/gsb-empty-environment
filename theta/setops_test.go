package theta_test

import (
	"math"
	"reflect"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

func unionSortedTest(a, b []uint64) []uint64 {
	out := make([]uint64, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) && j < len(b) {
		switch {
		case a[i] < b[j]:
			out = append(out, a[i])
			i++
		case a[i] > b[j]:
			out = append(out, b[j])
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	out = append(out, a[i:]...)
	out = append(out, b[j:]...)
	return out
}

func sketchFromHashes(lgK int, seed uint64, hashes ...uint64) *theta.Sketch {
	s := theta.New(lgK, theta.WithSeed(seed))
	for _, h := range hashes {
		s.UpdateHash(h)
	}
	return s
}

func sortedHashes(hs []uint64) []uint64 {
	out := append([]uint64(nil), hs...)
	sortUint64Test(out)
	return out
}

func sortUint64Test(v []uint64) {
	for i := 1; i < len(v); i++ {
		for j := i; j > 0 && v[j-1] > v[j]; j-- {
			v[j-1], v[j] = v[j], v[j-1]
		}
	}
}

func assertEntries(t *testing.T, s *theta.Sketch, want []uint64) {
	t.Helper()
	got := s.Entries()
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("entries mismatch\n got=%v\nwant=%v", got, want)
	}
}

// TestSetOperationsExactHashOracle checks Union/Intersection/AnotB against a
// naive exact set oracle on crafted hash values, with capacity far larger
// than the candidate sets so every result stays in exact mode.
func TestSetOperationsExactHashOracle(t *testing.T) {
	const seed uint64 = 7
	aHashes := []uint64{1, 2, 3, 4, 5, 100, 200}
	bHashes := []uint64{3, 4, 5, 6, 7, 200, 300}

	A := sketchFromHashes(6, seed, aHashes...) // k = 64
	B := sketchFromHashes(6, seed, bHashes...)

	U := theta.Union(A, B)
	assertEntries(t, U, sortedHashes([]uint64{1, 2, 3, 4, 5, 6, 7, 100, 200, 300}))
	if U.Estimate() != 10 || U.Theta() != 1 {
		t.Fatalf("union: est=%v theta=%v", U.Estimate(), U.Theta())
	}

	I := theta.Intersection(A, B)
	assertEntries(t, I, []uint64{3, 4, 5, 200})
	if I.Estimate() != 4 {
		t.Fatalf("intersection estimate = %v, want 4", I.Estimate())
	}

	D := theta.AnotB(A, B)
	assertEntries(t, D, []uint64{1, 2, 100})
	if D.Estimate() != 3 {
		t.Fatalf("AnotB estimate = %v, want 3", D.Estimate())
	}

	DB := theta.AnotB(B, A)
	assertEntries(t, DB, []uint64{6, 7, 300})
	if DB.Estimate() != 3 {
		t.Fatalf("BnotA estimate = %v, want 3", DB.Estimate())
	}

	// Fluent methods must agree with package functions.
	if !reflect.DeepEqual(A.UnionWith(B).Entries(), U.Entries()) {
		t.Fatal("UnionWith method disagrees with Union")
	}
	if !reflect.DeepEqual(A.IntersectWith(B).Entries(), I.Entries()) {
		t.Fatal("IntersectWith method disagrees with Intersection")
	}
	if !reflect.DeepEqual(A.AnotBWith(B).Entries(), D.Entries()) {
		t.Fatal("AnotBWith method disagrees with AnotB")
	}
	if !reflect.DeepEqual(theta.Difference(A, B).Entries(), D.Entries()) {
		t.Fatal("Difference alias disagrees with AnotB")
	}
}

// TestSetOperationsDifferentK verifies merging sketches with unequal nominal
// capacities: the result adopts the larger k and the theta rule still yields
// exact answers for small candidate sets.
func TestSetOperationsDifferentK(t *testing.T) {
	A := sketchFromHashes(4, 11, 10, 20, 30, 40, 50, 60, 70)             // k=16, 8 entries
	B := sketchFromHashes(8, 11, 30, 40, 50, 80, 90, 100, 110, 120, 130) // k=256

	if A.K() != 16 || B.K() != 256 {
		t.Fatal("test setup wrong")
	}
	U := theta.Union(A, B)
	if U.LGK() != 8 || U.K() != 256 {
		t.Fatalf("union result k = %d (lgK=%d), want 256", U.K(), U.LGK())
	}
	wantUnion := sortedHashes([]uint64{10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130})
	assertEntries(t, U, wantUnion)
	if U.Estimate() != 13 {
		t.Fatalf("hetero-k union estimate = %v, want 13", U.Estimate())
	}

	I := theta.Intersection(A, B)
	assertEntries(t, I, []uint64{30, 40, 50})
	if I.Estimate() != 3 {
		t.Fatalf("hetero-k intersection = %v, want 3", I.Estimate())
	}

	D := theta.AnotB(A, B)
	assertEntries(t, D, []uint64{10, 20, 60, 70})
	if D.Estimate() != 4 {
		t.Fatalf("hetero-k AnotB = %v, want 4", D.Estimate())
	}
}

// TestNestedAlgebraExact checks the Boolean identities
//
//	(A∩B) ∪ (A\B) == A
//	(A∪B) \ B       == A \ B
//	(A∪B) ∩ A       == A
//	(A\B) ∩ B       == ∅
//
// at the retained-hash level in exact mode.
func TestNestedAlgebraExact(t *testing.T) {
	A := sketchFromHashes(6, 3, 1, 2, 3, 4, 5, 6, 7, 8)
	B := sketchFromHashes(6, 3, 5, 6, 7, 8, 9, 10, 11)

	I := theta.Intersection(A, B)
	D := theta.AnotB(A, B)
	U := theta.Union(A, B)

	reconstructed := theta.Union(I, D)
	assertEntries(t, reconstructed, A.Entries())
	if reconstructed.Estimate() != float64(A.Count()) {
		t.Fatalf("(A∩B)∪(A\\B) estimate = %v, want %d", reconstructed.Estimate(), A.Count())
	}

	dFromUnion := theta.AnotB(U, B)
	assertEntries(t, dFromUnion, D.Entries())

	interWithUnion := theta.Intersection(U, A)
	assertEntries(t, interWithUnion, A.Entries())

	emptyAfterSubtract := theta.Intersection(D, B)
	if !emptyAfterSubtract.IsEmpty() || emptyAfterSubtract.Estimate() != 0 {
		t.Fatalf("(A\\B)∩B must be empty, got %v", emptyAfterSubtract.Entries())
	}

	// A \ A and A ∩ A.
	if !theta.AnotB(A, A).IsEmpty() {
		t.Fatal("A \\ A must be empty")
	}
	assertEntries(t, theta.Intersection(A, A), A.Entries())
	assertEntries(t, theta.Union(A, A), A.Entries())
}

// TestEmptyAndZeroIntersectionBoundaries exercises every empty boundary the
// spec calls out: empty sketches, disjoint sets and zero intersection.
func TestEmptyAndZeroIntersectionBoundaries(t *testing.T) {
	empty := theta.New(12)
	other := sketchFromHashes(12, 1, 10, 20, 30)

	cases := map[string]*theta.Sketch{
		"intersection(empty, other)": theta.Intersection(empty, other),
		"intersection(other, empty)": theta.Intersection(other, empty),
		"intersection(empty, empty)": theta.Intersection(empty, empty),
		"intersection(disjoint, disjoint)": theta.Intersection(
			sketchFromHashes(4, 1, 1, 2, 3),
			sketchFromHashes(4, 1, 4, 5, 6)),
	}
	for name, s := range cases {
		if !s.IsEmpty() {
			t.Errorf("%s: expected empty, entries=%v", name, s.Entries())
		}
		if s.Estimate() != 0 {
			t.Errorf("%s: Estimate = %v, want 0", name, s.Estimate())
		}
		if s.Theta() != 1 {
			t.Errorf("%s: empty result Theta = %v, want 1", name, s.Theta())
		}
		if s.LowerBound(2) != 0 || s.UpperBound(2) != 0 {
			t.Errorf("%s: empty bounds must be [0,0], got [%v,%v]",
				name, s.LowerBound(2), s.UpperBound(2))
		}
	}

	// Union with an empty sketch is the other sketch (same hash set).
	assertEntries(t, theta.Union(empty, other), other.Entries())
	assertEntries(t, theta.Union(other, empty), other.Entries())
	// AnotB against empty is the left sketch; empty minus anything is empty.
	assertEntries(t, theta.AnotB(other, empty), other.Entries())
	if !theta.AnotB(empty, other).IsEmpty() {
		t.Fatal("empty \\ other must be empty")
	}

	// Nil inputs are treated as empty rather than panicking.
	if !theta.Intersection(nil, other).IsEmpty() {
		t.Fatal("nil intersection should be empty")
	}
	assertEntries(t, theta.Union(nil, other), other.Entries())
}

// TestStringEndToEndOracle builds sketches from real string elements and
// compares set-op estimates with exact Go-set cardinalities on small data.
func TestStringEndToEndOracle(t *testing.T) {
	setA := []string{"user:1", "user:2", "user:3", "user:4", "user:5", "user:6"}
	setB := []string{"user:4", "user:5", "user:6", "user:7", "user:8", "user:9"}

	A := theta.New(8)
	B := theta.New(8)
	for _, s := range setA {
		A.UpdateString(s)
	}
	for _, s := range setB {
		B.UpdateString(s)
	}

	if U := theta.Union(A, B); U.Estimate() != 9 {
		t.Errorf("union estimate = %v, want 9", U.Estimate())
	}
	if I := theta.Intersection(A, B); I.Estimate() != 3 {
		t.Errorf("intersection estimate = %v, want 3", I.Estimate())
	}
	if D := theta.AnotB(A, B); D.Estimate() != 3 {
		t.Errorf("A\\B estimate = %v, want 3", D.Estimate())
	}
	if DB := theta.AnotB(B, A); DB.Estimate() != 3 {
		t.Errorf("B\\A estimate = %v, want 3", DB.Estimate())
	}
}

// TestUnionThetaRuleFormula verifies the exact required rule for sketches of
// different nominal k after convergence:
//
//	thetaR = min(thetaA, thetaB, kR-th smallest hash of the merged candidates)
//
// with kR = 2^max(lgKA, lgKB).
func TestUnionThetaRuleFormula(t *testing.T) {
	const seed uint64 = 101
	A := theta.New(9, theta.WithSeed(seed))  // kA = 512
	B := theta.New(11, theta.WithSeed(seed)) // kB = 2048
	for i := 0; i < 200_000; i++ {
		A.UpdateUint64(uint64(i))
	}
	for i := 0; i < 300_000; i++ {
		B.UpdateUint64(uint64(i + 1_000_000))
	}
	if A.Count() != 512 || B.Count() != 2048 || A.Theta() >= 1 || B.Theta() >= 1 {
		t.Fatalf("setup not converged: A count=%d theta=%v; B count=%d theta=%v",
			A.Count(), A.Theta(), B.Count(), B.Theta())
	}

	U := theta.Union(A, B)
	if U.LGK() != 11 || U.K() != 2048 {
		t.Fatalf("result k = %d, want 2048", U.K())
	}

	candidates := unionSortedTest(A.Entries(), B.Entries())
	if len(candidates) < U.K() {
		t.Fatalf("merged candidates %d < kR %d", len(candidates), U.K())
	}
	kth := theta.Unit(candidates[U.K()-1])
	wantTheta := math.Min(A.Theta(), math.Min(B.Theta(), kth))
	if math.Abs(U.Theta()-wantTheta) > 1e-15 {
		t.Errorf("Union theta = %.17g, want min(%.17g, %.17g, %.17g) = %.17g",
			U.Theta(), A.Theta(), B.Theta(), kth, wantTheta)
	}

	// The result estimate must be consistent with its retained count/theta.
	if want := float64(U.Count()) / U.Theta(); math.Abs(U.Estimate()-want) > 1e-12 {
		t.Errorf("Estimate %v != count/theta %v", U.Estimate(), want)
	}

	// The rule must also hold when the smaller-k sketch is the tighter one.
	A2 := theta.New(12, theta.WithSeed(seed)) // k = 4096
	B2 := theta.New(8, theta.WithSeed(seed))  // k = 256, tighter theta
	for i := 0; i < 5_000_000; i++ {
		A2.UpdateUint64(uint64(i))
	}
	for i := 0; i < 5_000_000; i++ {
		B2.UpdateUint64(uint64(i + 7_000_000))
	}
	U2 := theta.Union(A2, B2)
	c2 := unionSortedTest(A2.Entries(), B2.Entries())
	kth2 := theta.Unit(c2[U2.K()-1]) // kR = 4096
	want2 := math.Min(A2.Theta(), math.Min(B2.Theta(), kth2))
	if math.Abs(U2.Theta()-want2) > 1e-15 {
		t.Errorf("hetero-k tight case theta = %.17g want %.17g (A=%v B=%v kth=%v)",
			U2.Theta(), want2, A2.Theta(), B2.Theta(), kth2)
	}
	t.Logf("theta rule case1: A=%v B=%v kth=%v U=%v count=%d est=%.0f",
		A.Theta(), B.Theta(), kth, U.Theta(), U.Count(), U.Estimate())
	t.Logf("theta rule case2: A=%v B=%v kth=%v U=%v count=%d est=%.0f",
		A2.Theta(), B2.Theta(), kth2, U2.Theta(), U2.Count(), U2.Estimate())
}
