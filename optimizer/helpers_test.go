package optimizer

import (
	"math/rand"
	"sort"
	"testing"
)

// randomQuery builds a random well-formed query over n tables. The
// canonical operator tree is a random binary tree; extra predicates are
// attached to existing joins to create cyclic join graphs.
func randomQuery(rnd *rand.Rand, n int, allowOuter bool) *Query {
	q := &Query{Tables: make([]Table, n), Filters: make([][]Filter, n)}
	for i := 0; i < n; i++ {
		ncols := 2 + rnd.Intn(2)
		rows := float64(10 + rnd.Intn(9990))
		tbl := Table{Name: string(rune('a' + i)), Rows: rows}
		for c := 0; c < ncols; c++ {
			ndv := float64(1 + rnd.Intn(40))
			tbl.Columns = append(tbl.Columns, Column{Name: string(rune('x' + c)), NDV: ndv})
		}
		q.Tables[i] = tbl
		if rnd.Intn(3) == 0 {
			col := rnd.Intn(ncols)
			op := PredEq
			if rnd.Intn(2) == 0 {
				op = PredLt + PredOp(rnd.Intn(4))
			}
			q.Filters[i] = []Filter{{Column: ColumnRef{i, col}, Op: op, Value: int64(rnd.Intn(4))}}
		}
	}

	// Canonical tree: repeatedly merge two random components.
	comps := [][]int{}
	for i := 0; i < n; i++ {
		comps = append(comps, []int{i})
	}
	for len(comps) > 1 {
		i := rnd.Intn(len(comps))
		j := rnd.Intn(len(comps))
		for j == i {
			j = rnd.Intn(len(comps))
		}
		if i > j {
			i, j = j, i
		}
		left, right := comps[i], comps[j]
		typ := Inner
		if allowOuter && rnd.Intn(3) == 0 {
			typ = LeftOuter
		}
		je := JoinEdge{Type: typ, Left: left, Right: right}
		je.Preds = append(je.Preds, randomPred(rnd, q, left, right))
		// Extra predicates between the two operands create cyclic graphs.
		if rnd.Intn(2) == 0 {
			je.Preds = append(je.Preds, randomPred(rnd, q, left, right))
		}
		q.Joins = append(q.Joins, je)
		merged := append(append([]int{}, left...), right...)
		comps = append(comps[:j], comps[j+1:]...)
		comps = append(comps[:i], comps[i+1:]...)
		comps = append(comps, merged)
	}

	if rnd.Intn(2) == 0 {
		k := 1 + rnd.Intn(2)
		for i := 0; i < k; i++ {
			t := rnd.Intn(n)
			c := rnd.Intn(len(q.Tables[t].Columns))
			q.OrderBy = append(q.OrderBy, ColumnRef{t, c})
		}
	}
	switch rnd.Intn(3) {
	case 0:
		q.MemTuples = 0
	case 1:
		q.MemTuples = 50
	default:
		q.MemTuples = 500
	}
	return q
}

func randomPred(rnd *rand.Rand, q *Query, left, right []int) JoinPred {
	lt := left[rnd.Intn(len(left))]
	rt := right[rnd.Intn(len(right))]
	op := PredEq
	if rnd.Intn(5) == 0 {
		op = PredLt + PredOp(rnd.Intn(4))
	}
	return JoinPred{
		Left:  ColumnRef{lt, rnd.Intn(len(q.Tables[lt].Columns))},
		Right: ColumnRef{rt, rnd.Intn(len(q.Tables[rt].Columns))},
		Op:    op,
	}
}

// validatePlanStructure checks the invariants every generated plan must
// satisfy: all tables covered exactly once, every join operator used
// exactly once, and every left outer join applied to exactly its canonical
// operands (the TES/SES outer-join restriction).
func validatePlanStructure(t *testing.T, q *Query, p *Plan) {
	t.Helper()
	var joinIDs []int
	var walk func(n *Node) uint64
	walk = func(nd *Node) uint64 {
		switch nd.Op {
		case OpScan:
			return uint64(1) << nd.Table
		case OpSort:
			if nd.Right != nil {
				t.Errorf("sort node has a right child")
			}
			return walk(nd.Left)
		default:
			lm := walk(nd.Left)
			rm := walk(nd.Right)
			if lm&rm != 0 {
				t.Errorf("join %d: overlapping inputs", nd.JoinID)
			}
			je := q.Joins[nd.JoinID]
			if je.Type == LeftOuter {
				wantL, _ := maskOf(je.Left)
				wantR, _ := maskOf(je.Right)
				if lm != wantL || rm != wantR {
					t.Errorf("left outer join %d applied to (%b, %b), want exactly (%b, %b)",
						nd.JoinID, lm, rm, wantL, wantR)
				}
			}
			joinIDs = append(joinIDs, nd.JoinID)
			return lm | rm
		}
	}
	got := walk(p.Root)
	full := uint64(1)<<len(q.Tables) - 1
	if got != full {
		t.Errorf("plan covers tables %b, want %b", got, full)
	}
	sort.Ints(joinIDs)
	if len(joinIDs) != len(q.Joins) {
		t.Fatalf("plan uses %d join operators, want %d", len(joinIDs), len(q.Joins))
	}
	for i, id := range joinIDs {
		if id != i {
			t.Fatalf("join operator usage = %v, want each exactly once", joinIDs)
		}
	}
}
