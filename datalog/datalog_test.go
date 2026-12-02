package datalog

import (
	"errors"
	"fmt"
	"math/rand"
	"strings"
	"testing"
)

func tuplesToSet(ts []Tuple) map[string]Tuple {
	m := make(map[string]Tuple, len(ts))
	for _, t := range ts {
		m[t.key()] = t
	}
	return m
}

func sameTupleSet(a, b []Tuple) bool {
	sa, sb := tuplesToSet(a), tuplesToSet(b)
	if len(sa) != len(sb) {
		return false
	}
	for k := range sa {
		if _, ok := sb[k]; !ok {
			return false
		}
	}
	return true
}

func assertSameFacts(t *testing.T, got map[string]*Relation, want map[string][]Tuple) {
	t.Helper()
	for pred, expected := range want {
		gotSet := tuplesToSet(Query(got, pred))
		wantSet := tuplesToSet(expected)
		if len(gotSet) != len(wantSet) {
			t.Fatalf("predicate %s: got %d facts %v, want %d %v",
				pred, len(gotSet), Query(got, pred), len(wantSet), expected)
		}
		for k, tuple := range wantSet {
			if _, ok := gotSet[k]; !ok {
				t.Fatalf("predicate %s: missing expected tuple %v (got %v)",
					pred, tuple, Query(got, pred))
			}
		}
	}
}

func runBoth(t *testing.T, prog *Program, edb map[string][]Tuple) (map[string]*Relation, Stats, map[string]*Relation, Stats) {
	t.Helper()
	compiled, err := prog.Compile()
	if err != nil {
		t.Fatalf("compile: %v", err)
	}
	semi, semiStats, err := compiled.Eval(edb)
	if err != nil {
		t.Fatalf("semi-naive eval: %v", err)
	}
	naive, naiveStats, err := compiled.EvalNaive(edb)
	if err != nil {
		t.Fatalf("naive eval: %v", err)
	}
	for _, pred := range compiled.Preds {
		if !sameTupleSet(Query(semi, pred), Query(naive, pred)) {
			t.Fatalf("predicate %s diverges: semi=%v naive=%v",
				pred, Query(semi, pred), Query(naive, pred))
		}
	}
	return semi, semiStats, naive, naiveStats
}

func TestTransitiveClosure(t *testing.T) {
	prog, err := ParseProgram(`
		edge(1, 2). edge(2, 3). edge(3, 4).
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
	`)
	if err != nil {
		t.Fatal(err)
	}
	db, semiStats, _, naiveStats := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"path": {
			{1, 2}, {1, 3}, {1, 4},
			{2, 3}, {2, 4}, {3, 4},
		},
	})
	if semiStats.Probes >= naiveStats.Probes {
		t.Fatalf("semi-naive should probe less: semi=%d naive=%d",
			semiStats.Probes, naiveStats.Probes)
	}
	t.Logf("transitive closure: semi probes=%d rounds=%d, naive probes=%d rounds=%d",
		semiStats.Probes, semiStats.Rounds, naiveStats.Probes, naiveStats.Rounds)
}

func TestMutualRecursion(t *testing.T) {
	prog, err := ParseProgram(`
		edge(a, b). edge(b, c). edge(c, d).
		reachable(X, Y) :- edge(X, Y).
		reachable(X, Y) :- edge(X, Z), coReachable(Z, Y).
		coReachable(X, Y) :- reachable(X, Y).
	`)
	if err != nil {
		t.Fatal(err)
	}
	db, _, _, _ := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"reachable": {
			{"a", "b"}, {"a", "c"}, {"a", "d"},
			{"b", "c"}, {"b", "d"}, {"c", "d"},
		},
		"coReachable": {
			{"a", "b"}, {"a", "c"}, {"a", "d"},
			{"b", "c"}, {"b", "d"}, {"c", "d"},
		},
	})
}

func TestStratifiedNegation(t *testing.T) {
	prog, err := ParseProgram(`
		person(alice). person(bob). person(carol).
		friend(alice, bob). friend(bob, alice).
		lonely(X) :- person(X), !friend(X, Y).
		unlinked(X, Y) :- person(X), person(Y), !friend(X, Y), !friend(Y, X), X != Y.
	`)
	if err != nil {
		t.Fatal(err)
	}
	compiled, err := prog.Compile()
	if err != nil {
		t.Fatal(err)
	}
	if compiled.StratumOf["lonely"] <= compiled.StratumOf["friend"] {
		t.Fatalf("negated predicate must sit in a lower stratum: %+v", compiled.StratumOf)
	}
	if compiled.StratumOf["unlinked"] <= compiled.StratumOf["friend"] {
		t.Fatalf("unlinked must be stratified above friend")
	}
	db, _, _, _ := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"lonely": {{"carol"}},
		"unlinked": {
			{"alice", "carol"}, {"carol", "alice"},
			{"bob", "carol"}, {"carol", "bob"},
		},
	})
}

func TestMultiLayerNegation(t *testing.T) {
	prog, err := ParseProgram(`
		base(a). base(b). base(c).
		mid(X) :- base(X), X != c.
		top(X) :- base(X), !mid(X).
		deep(X) :- mid(X), !top(X).
	`)
	if err != nil {
		t.Fatal(err)
	}
	compiled, err := prog.Compile()
	if err != nil {
		t.Fatal(err)
	}
	if compiled.StratumCount() < 3 {
		t.Fatalf("expected at least 3 strata, got %d: %+v",
			compiled.StratumCount(), compiled.StratumOf)
	}
	db, _, _, _ := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"mid":  {{"a"}, {"b"}},
		"top":  {{"c"}},
		"deep": {{"a"}, {"b"}},
	})
}

func TestNonStratifiableCycle(t *testing.T) {
	cases := []string{
		`p(X) :- q(X).
		 q(X) :- r(X), !p(X).
		 r(a).`,
		`p(X) :- !p(X), base(X).
		 base(a).`,
	}
	for _, src := range cases {
		prog, err := ParseProgram(src)
		if err != nil {
			t.Fatal(err)
		}
		_, err = prog.Compile()
		if !errors.Is(err, ErrNonStratifiable) {
			t.Fatalf("expected ErrNonStratifiable for %q, got %v", src, err)
		}
	}
}

func TestSafety(t *testing.T) {
	cases := []string{
		`p(X, Y) :- edge(X, Z).`,
		`p(X, Y) :- edge(X), !blocked(Y).`,
		`p(X) :- edge(X), X != Y.`,
		`p(X) :- edge(Y).`,
	}
	for _, src := range cases {
		prog, err := ParseProgram(src)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := prog.Compile(); !errors.Is(err, ErrUnsafe) {
			t.Fatalf("expected ErrUnsafe for %q, got %v", src, err)
		}
	}
}

func TestConstraints(t *testing.T) {
	prog, err := ParseProgram(`
		num(1). num(2). num(3). num(4).
		pair(X, Y) :- num(X), num(Y), X < Y, Y <= 3.
		neq(X) :- num(X), X != 2.
		eq(X) :- num(X), X = 4.
	`)
	if err != nil {
		t.Fatal(err)
	}
	db, _, _, _ := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"pair": {{1, 2}, {1, 3}, {2, 3}},
		"neq":  {{1}, {3}, {4}},
		"eq":   {{4}},
	})
}

func TestExternalEDB(t *testing.T) {
	prog, err := ParseProgram(`
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
	`)
	if err != nil {
		t.Fatal(err)
	}
	edb := map[string][]Tuple{
		"edge": {
			{"x", "y"}, {"y", "z"},
		},
	}
	db, _, _, _ := runBoth(t, prog, edb)
	assertSameFacts(t, db, map[string][]Tuple{
		"path": {{"x", "y"}, {"y", "z"}, {"x", "z"}},
	})
}

func TestSemiNaiveSpeedupOnChain(t *testing.T) {
	const n = 80
	var sb strings.Builder
	for i := 0; i < n; i++ {
		fmt.Fprintf(&sb, "edge(%d, %d).\n", i, i+1)
	}
	sb.WriteString(`
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
	`)
	prog, err := ParseProgram(sb.String())
	if err != nil {
		t.Fatal(err)
	}
	_, semiStats, _, naiveStats := runBoth(t, prog, nil)
	expectedPaths := n * (n + 1) / 2
	expectedDerivations := expectedPaths + n
	if semiStats.Derivations != expectedDerivations {
		t.Fatalf("derivations=%d want %d", semiStats.Derivations, expectedDerivations)
	}
	if semiStats.Probes >= naiveStats.Probes {
		t.Fatalf("no incremental speedup: semi=%d naive=%d",
			semiStats.Probes, naiveStats.Probes)
	}
	speedup := float64(naiveStats.Probes) / float64(semiStats.Probes)
	if speedup < 2.0 {
		t.Fatalf("speedup too small: %.2fx (semi=%d naive=%d)",
			speedup, semiStats.Probes, naiveStats.Probes)
	}
	t.Logf("chain n=%d: semi probes=%d rounds=%d, naive probes=%d rounds=%d, speedup=%.2fx",
		n, semiStats.Probes, semiStats.Rounds, naiveStats.Probes, naiveStats.Rounds, speedup)
}

func TestRandomGraphDifferential(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	const nodes = 25
	var sb strings.Builder
	for i := 0; i < nodes; i++ {
		fmt.Fprintf(&sb, "node(%d).\n", i)
		for j := i + 1; j < nodes; j++ {
			if rng.Intn(2) == 0 {
				fmt.Fprintf(&sb, "edge(%d, %d).\n", i, j)
			}
		}
	}
	sb.WriteString(`
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
		reachable(X) :- path(0, X).
		isolated(X) :- node(X), !reachable(X).
	`)
	prog, err := ParseProgram(sb.String())
	if err != nil {
		t.Fatal(err)
	}
	semi, semiStats, naive, naiveStats := runBoth(t, prog, nil)
	if !sameTupleSet(Query(semi, "path"), Query(naive, "path")) {
		t.Fatal("path mismatch on random graph")
	}
	if !sameTupleSet(Query(semi, "isolated"), Query(naive, "isolated")) {
		t.Fatal("isolated mismatch on random graph")
	}
	if semiStats.Probes >= naiveStats.Probes {
		t.Fatalf("random graph: no speedup semi=%d naive=%d",
			semiStats.Probes, naiveStats.Probes)
	}
	t.Logf("random graph: path facts=%d semi probes=%d naive probes=%d",
		len(Query(semi, "path")), semiStats.Probes, naiveStats.Probes)
}

func TestTarjanSCCStructure(t *testing.T) {
	prog, err := ParseProgram(`
		a(X) :- ext(X).
		a(X) :- b(X).
		b(X) :- a(X), ext(X).
		c(X) :- a(X), !d(X).
		d(X) :- ext(X).
		ext(1).
	`)
	if err != nil {
		t.Fatal(err)
	}
	compiled, err := prog.Compile()
	if err != nil {
		t.Fatal(err)
	}
	foundRecursiveSCC := false
	for _, component := range compiled.SCCs {
		set := map[string]bool{}
		for _, p := range component {
			set[p] = true
		}
		if set["a"] && set["b"] {
			foundRecursiveSCC = true
		}
	}
	if !foundRecursiveSCC {
		t.Fatalf("a and b must share one SCC: %+v", compiled.SCCs)
	}
	if compiled.StratumOf["c"] <= compiled.StratumOf["d"] {
		t.Fatalf("c must be stratified above d: %+v", compiled.StratumOf)
	}
	db, _, _, _ := runBoth(t, prog, nil)
	assertSameFacts(t, db, map[string][]Tuple{
		"a": {{1}}, "b": {{1}}, "d": {{1}}, "c": {},
	})
}

func TestDeterministicOrderingAndParserRoundTrip(t *testing.T) {
	prog, err := ParseProgram(`
		edge(3, 4). edge(1, 2). edge(1, 3).
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
	`)
	if err != nil {
		t.Fatal(err)
	}
	compiled, err := prog.Compile()
	if err != nil {
		t.Fatal(err)
	}
	first, _, err := compiled.Eval(nil)
	if err != nil {
		t.Fatal(err)
	}
	second, _, err := compiled.Eval(nil)
	if err != nil {
		t.Fatal(err)
	}
	got1 := Query(first, "path")
	got2 := Query(second, "path")
	if len(got1) != len(got2) {
		t.Fatalf("non-deterministic result lengths: %d vs %d", len(got1), len(got2))
	}
	for i := range got1 {
		if got1[i].key() != got2[i].key() {
			t.Fatalf("non-deterministic ordering at %d: %v vs %v", i, got1, got2)
		}
	}
	if s := prog.Rules[0].String(); s != "edge(3, 4)." {
		t.Fatalf("rule round-trip = %q", s)
	}
}
