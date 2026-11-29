package dynamicfilter

import "testing"

func TestBuildTupleDomainNullSemantics(t *testing.T) {
	rows := [][]Value{
		{Null(), Int64(1)},
		{Int64(2), Int64(2)},
	}

	equality, err := BuildTupleDomain([]string{"a", "b"}, rows, BuildOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if equality.IsNone() {
		t.Fatalf("equality build must retain the fully non-NULL row: %s", equality)
	}
	if equality["a"].AllowsNull() || equality["b"].AllowsNull() {
		t.Fatalf("ordinary equality must exclude NULL: %s", equality)
	}
	if !equality["a"].Contains(Int64(2)) || !equality["b"].Contains(Int64(2)) {
		t.Fatalf("ordinary equality lost a valid key: %s", equality)
	}

	nullSafe, err := BuildTupleDomain([]string{"a", "b"}, rows, BuildOptions{NullSafe: true})
	if err != nil {
		t.Fatal(err)
	}
	if !nullSafe["a"].AllowsNull() {
		t.Fatalf("IS NOT DISTINCT FROM must retain the NULL allowance: %s", nullSafe)
	}
	if !nullSafe["a"].Contains(Int64(2)) || !nullSafe["b"].Contains(Int64(2)) {
		t.Fatalf("NULL-safe build lost non-NULL keys: %s", nullSafe)
	}
}

func TestEmptyBuildProducesNone(t *testing.T) {
	domain, err := BuildTupleDomain([]string{"k"}, nil, BuildOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if !domain.IsNone() {
		t.Fatalf("empty build must produce NONE: %s", domain)
	}
	if decision := domain.PruneSplit(SplitStats{}); !decision.Prune {
		t.Fatalf("NONE must prune even without statistics: %+v", decision)
	}

	allNull := [][]Value{{Null()}}
	equality, err := BuildTupleDomain([]string{"k"}, allNull, BuildOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if !equality.IsNone() {
		t.Fatalf("all-NULL equality build must be NONE: %s", equality)
	}
	nullSafe, err := BuildTupleDomain([]string{"k"}, allNull, BuildOptions{NullSafe: true})
	if err != nil {
		t.Fatal(err)
	}
	if nullSafe.IsNone() || !nullSafe["k"].IsNullOnly() {
		t.Fatalf("NULL-safe all-NULL build must match NULL: %s", nullSafe)
	}
}

func TestSplitStatsPruning(t *testing.T) {
	domain := Discrete(KindInt64, Int64(1), Int64(5))
	tuple := TupleDomain{"k": domain}
	disjoint := tuple.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(2), Int64(4), 0, 100),
	}})
	if !disjoint.Prune {
		t.Fatalf("disjoint min/max must prune: %+v", disjoint)
	}
	overlap := tuple.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(0), Int64(10), 100, 200),
	}})
	if overlap.Prune {
		t.Fatalf("overlapping stats must not prune: %+v", overlap)
	}
	if decision := tuple.PruneSplit(SplitStats{}); decision.Prune {
		t.Fatalf("missing statistics must be conservative: %+v", decision)
	}

	nullOnlySplit := SplitStats{Columns: map[string]ColumnStats{
		"k": {NullCount: 10, HasNullCount: true, RowCount: 10, HasRowCount: true},
	}}
	if decision := tuple.PruneSplit(nullOnlySplit); !decision.Prune {
		t.Fatalf("NULL-only split cannot match a non-NULL domain: %+v", decision)
	}
	withNull := domain.WithNull(true)
	if decision := (TupleDomain{"k": withNull}).PruneSplit(nullOnlySplit); decision.Prune {
		t.Fatalf("NULL-only split can match a NULL-safe domain: %+v", decision)
	}

	nullDomain := NullOnly(KindInt64)
	if decision := (TupleDomain{"k": nullDomain}).PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"k": NewColumnStats(Int64(1), Int64(2), 0, 10),
	}}); !decision.Prune {
		t.Fatalf("NULL-only domain cannot match non-NULL statistics: %+v", decision)
	}
}

func TestTupleDomainIntersectionAndMultiColumnPruning(t *testing.T) {
	left := TupleDomain{
		"a": Discrete(KindInt64, Int64(1), Int64(2), Int64(3)),
		"b": Discrete(KindString, String("x"), String("y")),
	}
	right := TupleDomain{
		"a": Discrete(KindInt64, Int64(2), Int64(4)),
		"b": Discrete(KindString, String("y"), String("z")),
	}
	intersection := IntersectTupleDomains(left, right)
	if got := intersection["a"]; got.Contains(Int64(1)) || got.Contains(Int64(4)) || !got.Contains(Int64(2)) {
		t.Fatalf("unexpected a-column intersection: %s", got)
	}
	if got := intersection["b"]; got.Contains(String("x")) || got.Contains(String("z")) || !got.Contains(String("y")) {
		t.Fatalf("unexpected b-column intersection: %s", got)
	}

	decision := intersection.PruneSplit(SplitStats{Columns: map[string]ColumnStats{
		"a": NewColumnStats(Int64(5), Int64(6), 0, 10),
		"b": NewColumnStats(String("y"), String("y"), 0, 10),
	}})
	if !decision.Prune || decision.Column != "a" {
		t.Fatalf("any impossible conjunct must prune the split: %+v", decision)
	}
}
