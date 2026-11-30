package ebpfverify

import "testing"

func TestBranchRefinementSoundnessFourBit(t *testing.T) {
	type interval struct{ lo, hi uint64 }
	var intervals []interval
	for lo := uint64(0); lo < 16; lo++ {
		for hi := lo; hi < 16; hi++ {
			intervals = append(intervals, interval{lo: lo, hi: hi})
		}
	}
	relations := []struct {
		r    relation
		want func(uint64, uint64) bool
	}{
		{relGT, func(a, b uint64) bool { return a > b }},
		{relGE, func(a, b uint64) bool { return a >= b }},
		{relLT, func(a, b uint64) bool { return a < b }},
		{relLE, func(a, b uint64) bool { return a <= b }},
	}

	for _, ia := range intervals {
		for _, ib := range intervals {
			a, err := ScalarRange(ia.lo, ia.hi)
			if err != nil {
				t.Fatal(err)
			}
			b, err := ScalarRange(ib.lo, ib.hi)
			if err != nil {
				t.Fatal(err)
			}
			for _, test := range relations {
				checkRefinement(t, a, b, ia.lo, ia.hi, ib.lo, ib.hi, test.r, test.want)
				checkRefinement(t, a, b, ia.lo, ia.hi, ib.lo, ib.hi, test.r.complement(), func(x, y uint64) bool {
					return !test.want(x, y)
				})
			}
			checkEqualityRefinement(t, a, b, ia.lo, ia.hi, ib.lo, ib.hi)
		}
	}
}

func checkRefinement(t *testing.T, a, b Scalar, alo, ahi, blo, bhi uint64, rel relation, predicate func(uint64, uint64) bool) {
	t.Helper()
	a2, b2, ok := refineOrdered(a, b, 64, false, rel)
	seen := false
	for av := alo; av <= ahi; av++ {
		for bv := blo; bv <= bhi; bv++ {
			if !predicate(av, bv) {
				continue
			}
			seen = true
			if !ok {
				t.Fatalf("refinement %v([%d,%d],[%d,%d]) wrongly reports infeasible for (%d,%d)",
					rel, alo, ahi, blo, bhi, av, bv)
			}
			checkScalarContains(t, a2, av, "refinement %v lhs", rel)
			checkScalarContains(t, b2, bv, "refinement %v rhs", rel)
		}
	}
	if !seen && ok {
		// An over-approximation of an infeasible branch is permitted; it is
		// only a precision loss, never a soundness violation.
		_ = a2
		_ = b2
	}
}

func checkEqualityRefinement(t *testing.T, a, b Scalar, alo, ahi, blo, bhi uint64) {
	t.Helper()
	a2, b2, ok := refineEquality(a, b, 64)
	seenEq := false
	for av := alo; av <= ahi; av++ {
		if av < blo || av > bhi {
			continue
		}
		seenEq = true
		if !ok {
			t.Fatalf("equality refinement wrongly reports infeasible for %d", av)
		}
		checkScalarContains(t, a2, av, "equality lhs")
		checkScalarContains(t, b2, av, "equality rhs")
	}
	if !seenEq {
		return
	}

	seenNE := false
	a3, b3, ok3 := refineNotEqual(a, b, 64)
	for av := alo; av <= ahi; av++ {
		for bv := blo; bv <= bhi; bv++ {
			if av == bv {
				continue
			}
			seenNE = true
			if !ok3 {
				t.Fatalf("not-equal refinement wrongly reports infeasible for (%d,%d)", av, bv)
			}
			checkScalarContains(t, a3, av, "not-equal lhs")
			checkScalarContains(t, b3, bv, "not-equal rhs")
		}
	}
	if !seenNE {
		return
	}
}
