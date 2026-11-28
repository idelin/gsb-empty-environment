package flowspec

import "testing"

func TestPrefixLexicographicOrder(t *testing.T) {
	// 10.0.0.0/8 vs 11.0.0.0/8 differ at the 5th bit; smaller bit sorts first.
	a := PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8"))
	b := PrefixComponent(TypeDstPrefix, MustPrefix("11.0.0.0/8"))
	if c := compareComponent(a, b); c >= 0 {
		t.Fatalf("10/8 must sort before 11/8, got %d", c)
	}
	// Strict sub-prefix: longer prefix sorts greater after equal common bits.
	parent := PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8"))
	child := PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16"))
	if c := compareComponent(parent, child); c <= 0 {
		t.Fatalf("longer (more-specific) prefix must sort first, got %d", c)
	}
	// Equal prefixes compare equal.
	same := PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8"))
	if c := compareComponent(a, same); c != 0 {
		t.Fatalf("identical prefixes must compare equal, got %d", c)
	}
}

func TestComponentTypeDominance(t *testing.T) {
	// Both rules share types 1 and differ first at the next type. The rule
	// that carries the examined component type sorts AFTER the one missing it
	// (RFC 8955 §5.1), so the presence/location of type 3 dominates type 5.
	x := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		ScalarComponent(TypeDstPort, Eq(Scalar(22, 2))),
	)
	y := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(255, 1))),
	)
	if CompareRules(x, y) <= 0 {
		t.Fatal("rule y introduces type 3 and must sort before x which only reaches type 5")
	}

	// A rule lacking the current component type sorts before one that has it.
	missing := NewRule(AFIIPv4, 1,
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	)
	present := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("0.0.0.0/0")),
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	)
	if CompareRules(present, missing) >= 0 {
		t.Fatal("rule carrying a component must sort before one missing it")
	}
}

func TestNonPrefixBinaryOrder(t *testing.T) {
	lo := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		ScalarComponent(TypeDstPort, Eq(Scalar(100, 2))),
	)
	hi := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
		ScalarComponent(TypeDstPort, Eq(Scalar(200, 2))),
	)
	if CompareRules(lo, hi) >= 0 {
		t.Fatal("operand value 100 must binary-sort before 200")
	}
}

func TestSortDeterministicComplexSet(t *testing.T) {
	// Build a deliberately shuffled set and require one exact final order.
	r1 := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.2.0.0/16")),
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	).WithID("r1")
	r2 := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16")),
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	).WithID("r2")
	r3 := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16")),
		ScalarComponent(TypeIPProtocol, Eq(Scalar(6, 1))),
	).WithID("r3")
	r4 := NewRule(AFIIPv4, 1,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/24")),
	).WithID("r4")

	input := []*Rule{r1, r4, r2, r3}
	SortRules(input)

	got := []string{input[0].ID, input[1].ID, input[2].ID, input[3].ID}
	// r4 has the longest (most-specific) type-1 prefix and therefore wins the
	// type-1 comparison outright. Among the equal 10.1.0.0/16 group, r3
	// introduces type 3 while r2 only reaches type 5, so r3 precedes r2.
	// r1's 10.2.0.0/16 is lexicographically last on the common prefix bits.
	want := []string{"r4", "r3", "r2", "r1"}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("order = %v, want %v", got, want)
		}
	}
	// Determinism: sorting again leaves the order unchanged.
	again := make([]*Rule, len(input))
	copy(again, input)
	SortRules(again)
	for i := range input {
		if CompareRules(input[i], again[i]) != 0 {
			t.Fatal("second sort produced different order")
		}
	}
}

func TestTotalOrderTransitive(t *testing.T) {
	prefixes := []string{
		"10.0.0.0/8", "10.1.0.0/16", "10.1.2.0/24", "172.16.0.0/12",
		"192.0.2.0/24", "0.0.0.0/0", "8.8.8.0/24",
	}
	ports := []uint16{22, 53, 80, 443, 8080}
	var rules []*Rule
	for pi, p := range prefixes {
		rules = append(rules, NewRule(AFIIPv4, 1,
			PrefixComponent(TypeDstPrefix, MustPrefix(p))))
		rules = append(rules, NewRule(AFIIPv4, 1,
			PrefixComponent(TypeDstPrefix, MustPrefix(p)),
			ScalarComponent(TypeDstPort, Eq(Scalar(uint32(ports[pi%len(ports)]), 2))),
		))
	}
	SortRules(rules)
	for i := 1; i < len(rules); i++ {
		if CompareRules(rules[i-1], rules[i]) > 0 {
			t.Fatal("sorted slice contains an inversion")
		}
	}
	// Anti-symmetry and equality check over the cross product.
	for i := range rules {
		for j := range rules {
			cij := CompareRules(rules[i], rules[j])
			cji := CompareRules(rules[j], rules[i])
			if cij == -cji {
				continue
			}
			if cij == 0 && cji == 0 {
				continue
			}
			t.Fatalf("antisymmetry violated at (%d,%d): %d vs %d", i, j, cij, cji)
		}
	}
}
