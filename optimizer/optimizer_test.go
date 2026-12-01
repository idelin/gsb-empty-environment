package optimizer

import (
	"math"
	"testing"
)

// mkTables creates n tables with the given row counts and a uniform NDV
// for every column.
func mkTables(rows []float64, cols, ndv int) []Table {
	tabs := make([]Table, len(rows))
	for i, r := range rows {
		t := Table{Name: string(rune('a' + i)), Rows: r}
		for c := 0; c < cols; c++ {
			t.Columns = append(t.Columns, Column{Name: string(rune('x' + c)), NDV: float64(ndv)})
		}
		tabs[i] = t
	}
	return tabs
}

func eq(a, b ColumnRef) JoinPred { return JoinPred{Left: a, Right: b, Op: PredEq} }

func ref(t, c int) ColumnRef { return ColumnRef{Table: t, Column: c} }

// chainQuery builds a left-deep inner-join chain t0-t1-...-t(n-1).
func chainQuery(rows []float64) *Query {
	n := len(rows)
	q := &Query{Tables: mkTables(rows, 2, 50)}
	acc := []int{0}
	for i := 1; i < n; i++ {
		q.Joins = append(q.Joins, JoinEdge{
			Type:  Inner,
			Left:  append([]int{}, acc...),
			Right: []int{i},
			Preds: []JoinPred{eq(ref(i-1, 0), ref(i, 0))},
		})
		acc = append(acc, i)
	}
	return q
}

// starQuery builds a star with center t0.
func starQuery(rows []float64) *Query {
	n := len(rows)
	q := &Query{Tables: mkTables(rows, 2, 50)}
	acc := []int{0}
	for i := 1; i < n; i++ {
		q.Joins = append(q.Joins, JoinEdge{
			Type:  Inner,
			Left:  append([]int{}, acc...),
			Right: []int{i},
			Preds: []JoinPred{eq(ref(0, 0), ref(i, 0))},
		})
		acc = append(acc, i)
	}
	return q
}

// cycleQuery builds a 4-table cycle t0-t1-t2-t3-t0.
func cycleQuery(rows []float64) *Query {
	q := &Query{Tables: mkTables(rows, 2, 50)}
	q.Joins = []JoinEdge{
		{Type: Inner, Left: []int{0}, Right: []int{1},
			Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		{Type: Inner, Left: []int{0, 1}, Right: []int{2},
			Preds: []JoinPred{eq(ref(1, 0), ref(2, 0))}},
		{Type: Inner, Left: []int{0, 1, 2}, Right: []int{3},
			Preds: []JoinPred{eq(ref(2, 0), ref(3, 0)), eq(ref(3, 1), ref(0, 1))}},
	}
	return q
}

func optimizeAndCheck(t *testing.T, q *Query) *Plan {
	t.Helper()
	p, err := Optimize(q)
	if err != nil {
		t.Fatalf("Optimize: %v", err)
	}
	validatePlanStructure(t, q, p)
	want := bruteForceOptimal(t, q)
	if math.Abs(p.TotalCost-want) > 1e-6*math.Max(1, want) {
		t.Fatalf("cost %v != brute-force optimum %v\n%s", p.TotalCost, want, p)
	}
	return p
}

func TestChainQuery(t *testing.T) {
	optimizeAndCheck(t, chainQuery([]float64{1000, 10, 500, 2000, 100}))
}

func TestStarQuery(t *testing.T) {
	optimizeAndCheck(t, starQuery([]float64{10000, 100, 200, 50, 500, 40}))
}

func TestCyclicQuery(t *testing.T) {
	optimizeAndCheck(t, cycleQuery([]float64{1000, 500, 2000, 100}))
}

// rootJoin unwraps a possible top-level Sort and returns the topmost join.
func rootJoin(t *testing.T, p *Plan) *Node {
	t.Helper()
	n := p.Root
	if n.Op == OpSort {
		n = n.Left
	}
	if n.Op == OpScan {
		t.Fatalf("expected a join root, got scan")
	}
	return n
}

// TestOuterJoinRewritingBan pins down the TES/SES restrictions: the left
// outer join must keep exactly its canonical operands, so reorderings that
// would commute or associate across the outer join are never generated.
func TestOuterJoinRewritingBan(t *testing.T) {
	tabs := mkTables([]float64{1000, 100, 500}, 2, 50)

	// (R loj S) join T, the inner predicate references the null-supplying
	// side: joining S and T before the outer join is illegal.
	q1 := &Query{Tables: tabs, Joins: []JoinEdge{
		{Type: LeftOuter, Left: []int{0}, Right: []int{1},
			Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		{Type: Inner, Left: []int{0, 1}, Right: []int{2},
			Preds: []JoinPred{eq(ref(1, 0), ref(2, 0))}},
	}}
	p1 := optimizeAndCheck(t, q1)
	if r := rootJoin(t, p1); r.JoinID != 1 {
		t.Fatalf("q1: top join = j%d, want j1 (outer join must stay below)", r.JoinID)
	}

	// R loj (S join T): the outer join must see the fully joined right side.
	q2 := &Query{Tables: tabs, Joins: []JoinEdge{
		{Type: Inner, Left: []int{1}, Right: []int{2},
			Preds: []JoinPred{eq(ref(1, 0), ref(2, 0))}},
		{Type: LeftOuter, Left: []int{0}, Right: []int{1, 2},
			Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
	}}
	p2 := optimizeAndCheck(t, q2)
	r2 := rootJoin(t, p2)
	if r2.JoinID != 1 {
		t.Fatalf("q2: top join = j%d, want j1", r2.JoinID)
	}
	if r2.Right.Op == OpScan {
		t.Fatalf("q2: right side of the outer join must contain the S-T join")
	}

	// (R loj S) loj T: outer joins must not re-associate.
	q3 := &Query{Tables: tabs, Joins: []JoinEdge{
		{Type: LeftOuter, Left: []int{0}, Right: []int{1},
			Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		{Type: LeftOuter, Left: []int{0, 1}, Right: []int{2},
			Preds: []JoinPred{eq(ref(0, 0), ref(2, 0))}},
	}}
	p3 := optimizeAndCheck(t, q3)
	r3 := rootJoin(t, p3)
	if r3.JoinID != 1 {
		t.Fatalf("q3: top join = j%d, want j1", r3.JoinID)
	}
	inner := r3.Left
	for inner.Op == OpSort {
		inner = inner.Left
	}
	if inner.Op == OpScan || inner.JoinID != 0 {
		t.Fatalf("q3: left input of the top outer join must be the j0 outer join")
	}

	// R loj (S loj T): nested outer joins on the null-supplying side.
	q4 := &Query{Tables: tabs, Joins: []JoinEdge{
		{Type: LeftOuter, Left: []int{1}, Right: []int{2},
			Preds: []JoinPred{eq(ref(1, 0), ref(2, 0))}},
		{Type: LeftOuter, Left: []int{0}, Right: []int{1, 2},
			Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
	}}
	p4 := optimizeAndCheck(t, q4)
	r4 := rootJoin(t, p4)
	if r4.JoinID != 1 {
		t.Fatalf("q4: top join = j%d, want j1", r4.JoinID)
	}
	right := r4.Right
	for right.Op == OpSort {
		right = right.Left
	}
	if right.Op == OpScan || right.JoinID != 0 {
		t.Fatalf("q4: right input of the top outer join must be the j0 outer join")
	}
}

// TestInterestingOrderEliminatesTopSort verifies that the optimizer keeps
// the (locally more expensive) sort-merge plan in the Pareto frontier
// because its output order satisfies the ORDER BY, avoiding the top Sort.
func TestInterestingOrderEliminatesTopSort(t *testing.T) {
	tabs := mkTables([]float64{1000, 100}, 1, 10)
	mk := func(orderBy []ColumnRef) *Query {
		return &Query{
			Tables: tabs,
			Joins: []JoinEdge{
				{Type: Inner, Left: []int{0}, Right: []int{1},
					Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
			},
			OrderBy: orderBy,
		}
	}

	// Without ORDER BY the hash join is cheapest.
	pNoOrder := optimizeAndCheck(t, mk(nil))
	if pNoOrder.Root.Op != OpHashJoin {
		t.Fatalf("without ORDER BY: root = %v, want HashJoin\n%s", pNoOrder.Root.Op, pNoOrder)
	}

	// With ORDER BY on the join key the sort-merge join provides the
	// required order for free and beats hash-join-plus-sort.
	pOrder := optimizeAndCheck(t, mk([]ColumnRef{ref(0, 0)}))
	if pOrder.Root.Op != OpSortMergeJoin {
		t.Fatalf("with ORDER BY: root = %v, want SortMergeJoin\n%s", pOrder.Root.Op, pOrder)
	}
	if hasTopSort(pOrder) {
		t.Fatalf("unexpected top-level Sort:\n%s", pOrder)
	}

	// The Pareto frontier for the full set must contain both an unordered
	// (cheaper) and an ordered (interesting-order) plan.
	q := mk([]ColumnRef{ref(0, 0)})
	o, full, err := newOptimizer(q)
	if err != nil {
		t.Fatal(err)
	}
	var haveOrdered, haveUnordered bool
	for _, pl := range o.dp[full] {
		if provides(pl.order, q.OrderBy) {
			haveOrdered = true
		}
		if len(pl.order) == 0 {
			haveUnordered = true
		}
	}
	if !haveOrdered || !haveUnordered {
		t.Fatalf("frontier must keep ordered and unordered plans: ordered=%v unordered=%v",
			haveOrdered, haveUnordered)
	}
}

func hasTopSort(p *Plan) bool { return p.Root.Op == OpSort }

// TestInterestingOrderReusedByMergeJoin checks a three-table case where
// the output order of one sort-merge join is reused by the next one, so
// only the two base inputs of the first merge need explicit Sorts.
func TestInterestingOrderReusedByMergeJoin(t *testing.T) {
	tabs := mkTables([]float64{1000, 1000, 100}, 1, 10)
	q := &Query{
		Tables: tabs,
		Joins: []JoinEdge{
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
			{Type: Inner, Left: []int{0, 1}, Right: []int{2},
				Preds: []JoinPred{eq(ref(0, 0), ref(2, 0))}},
		},
		OrderBy: []ColumnRef{ref(0, 0)},
	}
	p := optimizeAndCheck(t, q)
	if p.Root.Op != OpSortMergeJoin {
		t.Fatalf("root = %v, want SortMergeJoin\n%s", p.Root.Op, p)
	}
	left := p.Root.Left
	if left.Op != OpSortMergeJoin {
		t.Fatalf("left input of the top merge join = %v, want SortMergeJoin (order reused, no re-sort)\n%s", left.Op, p)
	}
	// The top merge join consumes the order produced by the lower merge
	// join directly: only the three base inputs are sorted explicitly,
	// the (large) intermediate result is never re-sorted.
	if got := countOps(p.Root, OpSort); got != 3 {
		t.Fatalf("plan has %d Sort operators, want exactly 3 (base inputs only)\n%s", got, p)
	}
}

func countOps(n *Node, op OpType) int {
	if n == nil {
		return 0
	}
	c := 0
	if n.Op == op {
		c = 1
	}
	return c + countOps(n.Left, op) + countOps(n.Right, op)
}

// TestHashJoinBuildSideAndSpill verifies build-side selection and the
// memory-overflow penalty.
func TestHashJoinBuildSideAndSpill(t *testing.T) {
	// The optimizer must build on the small side when the large side
	// would spill.
	tabs := mkTables([]float64{100, 100000}, 1, 100)
	q := &Query{
		Tables: tabs,
		Joins: []JoinEdge{
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		},
		MemTuples: 1000,
	}
	p := optimizeAndCheck(t, q)
	if p.Root.Op != OpHashJoin {
		t.Fatalf("root = %v, want HashJoin\n%s", p.Root.Op, p)
	}
	build := p.Root.Right
	if p.Root.BuildLeft {
		build = p.Root.Left
	}
	if build.Card != 100 {
		t.Fatalf("hash join builds on card=%v, want the small side (100)\n%s", build.Card, p)
	}

	// Spill penalty formula: 2*(build+probe)*(build/mem - 1) on overflow.
	if got := hashSpillPenalty(2000, 500, 1000); got != 2*2500.0*(2-1) {
		t.Fatalf("spill penalty = %v, want %v", got, 2*2500.0*(2-1))
	}
	if got := hashSpillPenalty(1000, 500, 1000); got != 0 {
		t.Fatalf("no overflow: penalty = %v, want 0", got)
	}
	if got := hashSpillPenalty(1e9, 1e9, 0); got != 0 {
		t.Fatalf("unbounded memory: penalty = %v, want 0", got)
	}

	// With unbounded memory the optimal cost is identical: the bounded
	// run avoided the spill entirely by building on the small side.
	qUnbounded := *q
	qUnbounded.MemTuples = 0
	p2 := optimizeAndCheck(t, &qUnbounded)
	if p2.TotalCost != p.TotalCost {
		t.Fatalf("spill avoidance failed: bounded %v, unbounded %v", p.TotalCost, p2.TotalCost)
	}

	// When both inputs exceed the memory budget the spill is unavoidable
	// and the total cost matches the formula exactly:
	// scans(2000+3000) + build+probe(5000) + spill(2*5000*(2000/1000-1)).
	qSpill := &Query{
		Tables: mkTables([]float64{2000, 3000}, 1, 100),
		Joins: []JoinEdge{
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		},
		MemTuples: 1000,
	}
	pSpill := optimizeAndCheck(t, qSpill)
	if pSpill.Root.Op != OpHashJoin {
		t.Fatalf("root = %v, want HashJoin\n%s", pSpill.Root.Op, pSpill)
	}
	want := 2000.0 + 3000.0 + 5000.0 + 2*5000.0*(2000.0/1000.0-1)
	if pSpill.TotalCost != want {
		t.Fatalf("spill cost = %v, want exactly %v\n%s", pSpill.TotalCost, want, pSpill)
	}
}

// TestNonEquiJoin verifies that theta-only joins use nested-loop joins.
func TestNonEquiJoin(t *testing.T) {
	tabs := mkTables([]float64{100, 200}, 1, 50)
	q := &Query{
		Tables: tabs,
		Joins: []JoinEdge{
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{{Left: ref(0, 0), Right: ref(1, 0), Op: PredLt}}},
		},
	}
	p := optimizeAndCheck(t, q)
	if p.Root.Op != OpNestedLoopJoin {
		t.Fatalf("theta join: root = %v, want NestedLoopJoin\n%s", p.Root.Op, p)
	}
}

// TestSingleTableAndValidation covers degenerate and malformed queries.
func TestSingleTableAndValidation(t *testing.T) {
	q := &Query{
		Tables:  mkTables([]float64{500}, 2, 50),
		OrderBy: []ColumnRef{ref(0, 1)},
	}
	p, err := Optimize(q)
	if err != nil {
		t.Fatal(err)
	}
	if p.Root.Op != OpSort || p.Root.Left.Op != OpScan {
		t.Fatalf("single table with ORDER BY: want Sort(Scan), got\n%s", p)
	}

	// Too many tables.
	big := &Query{Tables: mkTables(make([]float64, MaxTables+1), 1, 10)}
	if _, err := Optimize(big); err == nil {
		t.Fatalf("expected an error for %d tables", MaxTables+1)
	}

	// Disconnected canonical tree (the second join cannot merge).
	bad := &Query{
		Tables: mkTables([]float64{10, 10, 10}, 1, 10),
		Joins: []JoinEdge{
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
			{Type: Inner, Left: []int{0}, Right: []int{1},
				Preds: []JoinPred{eq(ref(0, 0), ref(1, 0))}},
		},
	}
	if _, err := Optimize(bad); err == nil {
		t.Fatalf("expected an error for a malformed canonical tree")
	}
}

// TestTwelveTables exercises the maximum supported size.
func TestTwelveTables(t *testing.T) {
	rows := []float64{1000, 50, 200, 5000, 30, 800, 120, 4000, 60, 900, 250, 1500}
	q := chainQuery(rows)
	// Add a few extra predicates to make the graph cyclic.
	q.Joins[3].Preds = append(q.Joins[3].Preds, eq(ref(0, 1), ref(4, 1)))
	q.Joins[7].Preds = append(q.Joins[7].Preds, eq(ref(2, 1), ref(8, 1)))
	q.Joins[10].Preds = append(q.Joins[10].Preds, eq(ref(5, 1), ref(11, 1)))
	q.OrderBy = []ColumnRef{ref(0, 0)}
	q.MemTuples = 100
	p, err := Optimize(q)
	if err != nil {
		t.Fatalf("Optimize: %v", err)
	}
	validatePlanStructure(t, q, p)
}
