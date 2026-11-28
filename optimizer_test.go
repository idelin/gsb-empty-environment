package cascades

import (
	"errors"
	"strings"
	"testing"
)

func testCatalog() *Catalog {
	table := func(name string, rows float64, cols ...string) *TableStats {
		t := NewTable(name, rows, map[string]ColumnStats{})
		for _, c := range cols {
			t.Columns[c] = ColumnStats{Distinct: rows, Min: 1, Max: rows}
		}
		return t
	}
	a := table("A", 10000, "id", "fk", "grp", "x")
	b := table("B", 10000, "id", "aid", "gk", "y")
	c := table("C", 5000, "id", "bid", "z")
	d := table("D", 400, "id", "cid", "w")
	a.Indexes = []Index{NewIndex("a_id", Col("A", "id")), NewIndex("a_grp", Col("A", "grp"))}
	b.Indexes = []Index{NewIndex("b_aid", Col("B", "aid"))}
	return NewCatalog(a, b, c, d)
}

func fourTableJoin() *LogicalExpr {
	a, b := Scan("A"), Scan("B")
	c, d := Scan("C"), Scan("D")
	j1 := InnerJoin(a, b, Eq(Col("A", "id"), Col("B", "aid")))
	j2 := InnerJoin(j1, c, Eq(Col("B", "id"), Col("C", "bid")))
	return InnerJoin(j2, d, Eq(Col("C", "id"), Col("D", "cid")))
}

func TestFourTableJoinExplorationTerminates(t *testing.T) {
	m := NewMemo(testCatalog())
	root := m.Insert(fourTableJoin())
	m.Explore()
	if err := m.Validate(); err != nil {
		t.Fatal(err)
	}
	if n := m.ExpressionCount(root); n < 10 {
		t.Fatalf("expected join exploration to add alternatives, got %d", n)
	}
	if m.totalExpressionCount() > 2000 {
		t.Fatalf("join enumeration exploded: %d expressions", m.totalExpressionCount())
	}
	if m.MergeCount() == 0 {
		t.Fatal("expected duplicate logical expressions during join enumeration to trigger group merges")
	}
	apps := m.RuleApplications()
	if apps["join-commutativity"] == 0 || apps["join-associativity-left"] == 0 {
		t.Fatalf("missing join rules: %#v", apps)
	}
	exprCount := m.totalExpressionCount()
	totalApplications := 0
	for _, n := range apps {
		totalApplications += n
	}
	m.Explore()
	if m.totalExpressionCount() != exprCount {
		t.Fatalf("second exploration pass changed expression count: %d -> %d", exprCount, m.totalExpressionCount())
	}
	after := m.RuleApplications()
	afterTotal := 0
	for _, n := range after {
		afterTotal += n
	}
	if afterTotal != totalApplications {
		t.Fatalf("a rule re-fired on an already explored expression: %d -> %d", totalApplications, afterTotal)
	}
}

func TestGroupMergeRewritesParentsAndDeduplicates(t *testing.T) {
	m := NewMemo(testCatalog())
	m.Insert(Scan("A"))
	scanA := m.Root()
	m.Insert(Filter(Scan("A"), True()))
	filteredA := m.Root()
	if scanA == filteredA {
		t.Fatal("test setup expects distinct groups")
	}
	m.Insert(InnerJoin(Scan("A"), Scan("B"), Eq(Col("A", "id"), Col("B", "aid"))))
	joinWithScan := m.Root()
	m.Insert(InnerJoin(Filter(Scan("A"), True()), Scan("B"), Eq(Col("A", "id"), Col("B", "aid"))))
	joinWithFilter := m.Root()
	if joinWithScan == joinWithFilter {
		t.Fatal("test setup expects distinct parent groups")
	}
	m.MergeGroups(scanA, filteredA)
	if err := m.Validate(); err != nil {
		t.Fatal(err)
	}
	if m.Find(joinWithScan) != m.Find(joinWithFilter) {
		t.Fatal("parents were not re-deduplicated into one group after group merge")
	}
	g := m.Group(joinWithScan)
	canonical := m.Find(scanA)
	for _, e := range g.Expressions {
		for _, child := range e.Children {
			if child != m.Find(child) {
				t.Fatalf("stale child reference %d", child)
			}
		}
	}
	if len(g.Expressions) != 1 {
		t.Fatalf("expected one deduplicated parent expression, got %d", len(g.Expressions))
	}
	if !containsGroup(g.Expressions[0].Children, canonical) {
		t.Fatalf("rewritten parent does not reference canonical group %d", canonical)
	}
}

func TestIndexOrderAvoidsSortForMergeJoinAndStreamAgg(t *testing.T) {
	cat := testCatalog()
	cat.Tables["A"].Indexes = []Index{NewIndex("a_id", Col("A", "id")), NewIndex("a_grp", Col("A", "grp"))}
	cat.Tables["B"].Indexes = []Index{NewIndex("b_aid", Col("B", "aid"))}
	opt := NewOptimizer(cat)

	join := InnerJoin(Scan("A"), Scan("B"), Eq(Col("A", "id"), Col("B", "aid")))
	plan, err := opt.OptimizeNoPrune(join, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	if plan.Op != MergeJoin {
		t.Fatalf("expected MergeJoin using index order, got:\n%s", plan)
	}
	if plan.HasOperator(Sort) {
		t.Fatalf("merge join should not need Sort:\n%s", plan)
	}

	cat2 := testCatalog()
	cat2.Tables["A"].Indexes = []Index{NewIndex("a_grp", Col("A", "grp"))}
	opt2 := NewOptimizer(cat2)
	agg := Aggregate(Scan("A"), []ColumnRef{Col("A", "grp")}, Count(Col("A", "id")))
	aggPlan, err := opt2.OptimizeNoPrune(agg, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	if aggPlan.Op != StreamAgg {
		t.Fatalf("expected StreamAgg using index order, got:\n%s", aggPlan)
	}
	if aggPlan.HasOperator(Sort) {
		t.Fatalf("stream aggregate should not need Sort:\n%s", aggPlan)
	}

	unqualified := Aggregate(Scan("A"), []ColumnRef{Col("grp")}, Count(Col("id")))
	unqualifiedPlan, err := NewOptimizer(cat2).OptimizeNoPrune(unqualified, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	if unqualifiedPlan.Op != StreamAgg || unqualifiedPlan.HasOperator(Sort) {
		t.Fatalf("unqualified group-by should match index order, got:\n%s", unqualifiedPlan)
	}
}

func TestCostUpperBoundIsExact(t *testing.T) {
	opt := NewOptimizer(testCatalog())
	root := fourTableJoin()
	full, err := opt.OptimizeNoPrune(root, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	bounded, err := NewOptimizer(testCatalog()).Optimize(root, NoProps(), full.Cost.Total*1.0001)
	if err != nil {
		t.Fatal(err)
	}
	if planKey(full) != planKey(bounded) {
		t.Fatalf("bounded and exhaustive plans differ:\nfull:\n%s\nbounded:\n%s", full, bounded)
	}
	if full.Cost.Total != bounded.Cost.Total {
		t.Fatalf("costs differ: %v vs %v", full.Cost.Total, bounded.Cost.Total)
	}
	_, err = NewOptimizer(testCatalog()).Optimize(root, NoProps(), full.Cost.Total*0.5)
	if !errors.Is(err, ErrCostUpperBound) {
		t.Fatalf("expected ErrCostUpperBound, got %v", err)
	}
}

func TestPredicatePushdownCardinalityChangesPlan(t *testing.T) {
	cat := testCatalog()
	cat.Tables["A"].Rows = 10000
	cat.Tables["B"].Rows = 10000
	cat.Tables["A"].Indexes = []Index{NewIndex("a_id", Col("A", "id"))}
	cat.Tables["B"].Indexes = []Index{NewIndex("b_aid", Col("B", "aid"))}
	base := InnerJoin(Scan("A"), Scan("B"), Eq(Col("A", "id"), Col("B", "aid")))
	opt := NewOptimizer(cat)
	unfiltered, err := opt.OptimizeNoPrune(base, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	if unfiltered.Op != MergeJoin {
		t.Fatalf("expected merge join without a selective filter, got:\n%s", unfiltered)
	}

	filtered := Filter(base, ConstEq(Col("A", "x"), 7))
	opt2 := NewOptimizer(cat)
	plan, err := opt2.OptimizeNoPrune(filtered, NoProps())
	if err != nil {
		t.Fatal(err)
	}
	if plan.Op != HashJoin {
		t.Fatalf("selective pushed filter should flip to HashJoin, got:\n%s", plan)
	}
	foundFilter := false
	plan.Walk(func(n *Plan) {
		if n.Op == PhysFilter && n.Predicate != nil && strings.Contains(n.Predicate.String(), "A.x") {
			foundFilter = true
			if n.Rows >= 100 {
				t.Fatalf("pushed filter group has wrong cardinality: %.2f", n.Rows)
			}
		}
	})
	if !foundFilter {
		t.Fatalf("filter was not pushed below the join:\n%s", plan)
	}
}

func TestPropertiesAndEnforcerSelection(t *testing.T) {
	cat := testCatalog()
	for _, table := range cat.Tables {
		table.Indexes = nil
	}
	req := RequireOrder(Asc(Col("A", "grp")))
	plan, err := NewOptimizer(cat).OptimizeNoPrune(Scan("A"), req)
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Props.Satisfies(req) {
		t.Fatalf("plan does not satisfy order: %s", plan.Props)
	}
	if !plan.HasOperator(Sort) {
		t.Fatalf("expected an enforcer when scan has no requested order:\n%s", plan)
	}

	cat2 := testCatalog()
	plan2, err := NewOptimizer(cat2).OptimizeNoPrune(Scan("A"), req)
	if err != nil {
		t.Fatal(err)
	}
	if plan2.Op != IndexScan || plan2.Index != "a_grp" {
		t.Fatalf("expected direct index order to beat seq scan + sort:\n%s", plan2)
	}
}

func TestDistributionEnforcerAndCombinedProperties(t *testing.T) {
	cat := testCatalog()
	dist := RequireDist(DistHashOn(Col("A", "id")))
	plan, err := NewOptimizer(cat).OptimizeNoPrune(Scan("A"), dist)
	if err != nil {
		t.Fatal(err)
	}
	if !plan.HasOperator(Exchange) || !plan.Props.Satisfies(dist) {
		t.Fatalf("expected Exchange enforcer for distribution, got:\n%s", plan)
	}

	combined := Require(OrderSpec{Asc(Col("A", "grp"))}, DistHashOn(Col("A", "id")))
	plan2, err := NewOptimizer(cat).OptimizeNoPrune(Scan("A"), combined)
	if err != nil {
		t.Fatal(err)
	}
	if !plan2.Props.Satisfies(combined) {
		t.Fatalf("combined property not satisfied: %s", plan2.Props)
	}
	if plan2.HasOperator(Sort) {
		t.Fatalf("index order should avoid Sort in combined request:\n%s", plan2)
	}
	if !plan2.HasOperator(Exchange) {
		t.Fatalf("expected distribution enforcer:\n%s", plan2)
	}
}

func TestMergeJoinSatisfiesOutputOrderDirectly(t *testing.T) {
	cat := testCatalog()
	cat.Tables["A"].Indexes = []Index{NewIndex("a_id", Col("A", "id"))}
	cat.Tables["B"].Indexes = []Index{NewIndex("b_aid", Col("B", "aid"))}
	join := InnerJoin(Scan("A"), Scan("B"), Eq(Col("A", "id"), Col("B", "aid")))
	req := RequireOrder(Asc(Col("A", "id")))
	plan, err := NewOptimizer(cat).OptimizeNoPrune(join, req)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Op != MergeJoin || plan.HasOperator(Sort) {
		t.Fatalf("expected direct merge order without Sort, got:\n%s", plan)
	}
	if !plan.Props.Satisfies(req) {
		t.Fatalf("merge output props do not satisfy request: %s", plan.Props)
	}
}
