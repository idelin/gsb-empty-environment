package theta_test

import (
	"testing"

	// The module root itself declares package theta via theta_facade.go.
	theta "prescreen.local/ps-9e30909d60"
	thetaSub "prescreen.local/ps-9e30909d60/theta"
)

// TestRootFacadeImport verifies that the module root re-exports the full
// Theta API under package name theta and stays in sync with the subpackage.
func TestRootFacadeImport(t *testing.T) {
	a := theta.New(6, theta.WithSeed(theta.DefaultSeed))
	b := theta.New(6, theta.WithSeed(theta.DefaultSeed))
	for _, h := range []uint64{1, 2, 3, 4} {
		a.AddHash(h)
	}
	for _, h := range []uint64{3, 4, 5, 6} {
		b.AddHash(h)
	}

	u := theta.Union(a, b)
	if u.Estimate() != 6 || u.Count() != 6 {
		t.Fatalf("root facade union: est=%v count=%d", u.Estimate(), u.Count())
	}
	if i := theta.Intersection(a, b); i.Estimate() != 2 {
		t.Fatalf("root facade intersection = %v, want 2", i.Estimate())
	}
	if d := theta.AnotB(a, b); d.Estimate() != 2 {
		t.Fatalf("root facade AnotB = %v, want 2", d.Estimate())
	}

	data, err := theta.Serialize(a)
	if err != nil {
		t.Fatal(err)
	}
	restored, err := theta.Deserialize(data)
	if err != nil {
		t.Fatal(err)
	}
	if restored.Count() != 4 {
		t.Fatalf("root facade deserialize count = %d", restored.Count())
	}

	// Type aliases must be the identical type as the canonical subpackage.
	var _ *theta.Sketch = thetaSub.New(4)
	var _ theta.Option = thetaSub.WithSeed(1)
	if theta.DefaultLGK != thetaSub.DefaultLGK || theta.DefaultSeed != thetaSub.DefaultSeed {
		t.Fatal("facade constants out of sync")
	}
}
