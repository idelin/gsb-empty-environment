package optimizer

import (
	"database/sql"
	"fmt"
	"math/rand"
	"sort"
	"testing"
)

// This file contains a small reference evaluator used to verify that every
// plan the optimizer produces is semantically equivalent to the canonical
// operator tree, evaluated on random table data. It is the executable
// proof that the TES/SES outer-join restrictions never produce a
// non-equivalent join tree.

type row []sql.NullInt64

type tableData []row

type evalResult struct {
	rows []row
	cols []ColumnRef
}

func val(v int64) sql.NullInt64 { return sql.NullInt64{Valid: true, Int64: v} }

// randomData generates random table contents; values are drawn from a
// small domain so joins produce both matches and non-matches.
func randomData(rnd *rand.Rand, q *Query) []tableData {
	data := make([]tableData, len(q.Tables))
	for t := range q.Tables {
		nrows := rnd.Intn(9)
		for i := 0; i < nrows; i++ {
			r := make(row, len(q.Tables[t].Columns))
			for c := range r {
				r[c] = val(int64(rnd.Intn(4)))
			}
			data[t] = append(data[t], r)
		}
	}
	return data
}

func evalScan(q *Query, data []tableData, t int) evalResult {
	res := evalResult{}
	for c := range q.Tables[t].Columns {
		res.cols = append(res.cols, ColumnRef{t, c})
	}
	for _, r := range data[t] {
		ok := true
		if len(q.Filters) > 0 {
			for _, f := range q.Filters[t] {
				if !applyOp(r[f.Column.Column], f.Op, val(f.Value)) {
					ok = false
					break
				}
			}
		}
		if ok {
			res.rows = append(res.rows, r)
		}
	}
	return res
}

// applyOp evaluates "a <op> b" under three-valued logic: any NULL operand
// makes the predicate not-true.
func applyOp(a sql.NullInt64, op PredOp, b sql.NullInt64) bool {
	if !a.Valid || !b.Valid {
		return false
	}
	switch op {
	case PredEq:
		return a.Int64 == b.Int64
	case PredLt:
		return a.Int64 < b.Int64
	case PredLE:
		return a.Int64 <= b.Int64
	case PredGt:
		return a.Int64 > b.Int64
	case PredGE:
		return a.Int64 >= b.Int64
	}
	return false
}

func colIndex(cols []ColumnRef) map[ColumnRef]int {
	m := make(map[ColumnRef]int, len(cols))
	for i, c := range cols {
		m[c] = i
	}
	return m
}

// predMatcher returns a predicate over (left row, right row) evaluating
// all conjuncts of je under three-valued logic.
func predMatcher(je *JoinEdge, l, r evalResult) func(row, row) bool {
	lpos, rpos := colIndex(l.cols), colIndex(r.cols)
	return func(lr, rr row) bool {
		for _, p := range je.Preds {
			var a, b sql.NullInt64
			if i, ok := lpos[p.Left]; ok {
				a = lr[i]
			} else {
				a = rr[rpos[p.Left]]
			}
			if i, ok := lpos[p.Right]; ok {
				b = lr[i]
			} else {
				b = rr[rpos[p.Right]]
			}
			if !applyOp(a, p.Op, b) {
				return false
			}
		}
		return true
	}
}

// joinRows evaluates one join operator over two inputs with a nested loop,
// honoring the join type. It is used for the canonical tree and as the
// semantics of nested-loop and hash joins in optimized plans.
func joinRows(q *Query, je *JoinEdge, l, r evalResult) evalResult {
	res := evalResult{cols: append(append([]ColumnRef{}, l.cols...), r.cols...)}
	match := predMatcher(je, l, r)
	for _, lr := range l.rows {
		matched := false
		for _, rr := range r.rows {
			if match(lr, rr) {
				matched = true
				res.rows = append(res.rows, append(append(row{}, lr...), rr...))
			}
		}
		if !matched && je.Type == LeftOuter {
			padded := append(append(row{}, lr...), make(row, len(r.cols))...)
			res.rows = append(res.rows, padded)
		}
	}
	return res
}

// evalCanonical evaluates the canonical operator tree (the joins folded in
// the order given by the query) - the semantics every plan must preserve.
func evalCanonical(q *Query, data []tableData) evalResult {
	comps := map[uint64]evalResult{}
	for t := range q.Tables {
		comps[uint64(1)<<t] = evalScan(q, data, t)
	}
	for i := range q.Joins {
		je := &q.Joins[i]
		lm, _ := maskOf(je.Left)
		rm, _ := maskOf(je.Right)
		l, r := comps[lm], comps[rm]
		delete(comps, lm)
		delete(comps, rm)
		comps[lm|rm] = joinRows(q, je, l, r)
	}
	return comps[uint64(1)<<len(q.Tables)-1]
}

// compareCells orders non-NULL values ascending, NULLs last.
func compareCells(a, b sql.NullInt64) int {
	if !a.Valid && !b.Valid {
		return 0
	}
	if !a.Valid {
		return 1
	}
	if !b.Valid {
		return -1
	}
	switch {
	case a.Int64 < b.Int64:
		return -1
	case a.Int64 > b.Int64:
		return 1
	}
	return 0
}

// sortRowsBy sorts rows by the given columns (NULLs last).
func sortRowsBy(rows []row, cols []ColumnRef, keys []ColumnRef) {
	pos := colIndex(cols)
	sort.SliceStable(rows, func(i, j int) bool {
		for _, k := range keys {
			if c := compareCells(rows[i][pos[k]], rows[j][pos[k]]); c != 0 {
				return c < 0
			}
		}
		return false
	})
}

// evalSMJ evaluates a sort-merge join honestly: both inputs are sorted on
// the equi keys and matches are emitted in sorted order (unmatched left
// rows are null-padded for outer joins).
func evalSMJ(q *Query, je *JoinEdge, l, r evalResult) evalResult {
	lpos := colIndex(l.cols)
	var lkeys, rkeys []ColumnRef
	for _, p := range je.Preds {
		if p.Op != PredEq {
			continue
		}
		if _, ok := lpos[p.Left]; ok {
			lkeys = append(lkeys, p.Left)
			rkeys = append(rkeys, p.Right)
		} else {
			lkeys = append(lkeys, p.Right)
			rkeys = append(rkeys, p.Left)
		}
	}
	sortRowsBy(l.rows, l.cols, lkeys)
	sortRowsBy(r.rows, r.cols, rkeys)
	res := evalResult{cols: append(append([]ColumnRef{}, l.cols...), r.cols...)}
	match := predMatcher(je, l, r)
	for _, lr := range l.rows {
		matched := false
		for _, rr := range r.rows {
			if match(lr, rr) {
				matched = true
				res.rows = append(res.rows, append(append(row{}, lr...), rr...))
			}
		}
		if !matched && je.Type == LeftOuter {
			padded := append(append(row{}, lr...), make(row, len(r.cols))...)
			res.rows = append(res.rows, padded)
		}
	}
	return res
}

// evalNode evaluates a physical plan node honestly: each physical operator
// produces rows in the order the optimizer's cost model claims.
func evalNode(q *Query, data []tableData, nd *Node) evalResult {
	switch nd.Op {
	case OpScan:
		return evalScan(q, data, nd.Table)
	case OpSort:
		res := evalNode(q, data, nd.Left)
		sortRowsBy(res.rows, res.cols, nd.Keys)
		return res
	case OpNestedLoopJoin, OpHashJoin:
		l := evalNode(q, data, nd.Left)
		r := evalNode(q, data, nd.Right)
		return joinRows(q, &q.Joins[nd.JoinID], l, r)
	case OpSortMergeJoin:
		l := evalNode(q, data, nd.Left)
		r := evalNode(q, data, nd.Right)
		return evalSMJ(q, &q.Joins[nd.JoinID], l, r)
	}
	panic("unknown op")
}

// canonicalOrder reorders the columns of res into canonical
// (table, column) order so results of different plan shapes are
// comparable.
func canonicalOrder(q *Query, res evalResult) []row {
	pos := colIndex(res.cols)
	var perm []int
	for t := range q.Tables {
		for c := range q.Tables[t].Columns {
			perm = append(perm, pos[ColumnRef{t, c}])
		}
	}
	out := make([]row, len(res.rows))
	for i, r := range res.rows {
		nr := make(row, len(perm))
		for j, p := range perm {
			nr[j] = r[p]
		}
		out[i] = nr
	}
	return out
}

func encodeRows(rows []row) map[string]int {
	m := map[string]int{}
	for _, r := range rows {
		m[fmt.Sprint(r)]++
	}
	return m
}

func multisetEqual(a, b map[string]int) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if b[k] != v {
			return false
		}
	}
	return true
}

// checkOrdered verifies that rows are non-decreasing on the OrderBy keys.
func checkOrdered(t *testing.T, q *Query, res evalResult) {
	t.Helper()
	if len(q.OrderBy) == 0 {
		return
	}
	pos := colIndex(res.cols)
	for i := 1; i < len(res.rows); i++ {
		for _, k := range q.OrderBy {
			c := compareCells(res.rows[i-1][pos[k]], res.rows[i][pos[k]])
			if c > 0 {
				t.Fatalf("output not ordered by %v at row %d", q.OrderBy, i)
			}
			if c < 0 {
				break
			}
		}
	}
}

// TestSemanticEquivalence evaluates the canonical tree and every plan of
// the final Pareto frontier on random data and requires identical result
// multisets - including for queries with left outer joins, where any
// illegal reordering would change the result.
func TestSemanticEquivalence(t *testing.T) {
	rnd := rand.New(rand.NewSource(1))
	for iter := 0; iter < 1500; iter++ {
		n := 2 + rnd.Intn(5)
		q := randomQuery(rnd, n, true)
		data := randomData(rnd, q)
		want := encodeRows(canonicalOrder(q, evalCanonical(q, data)))

		o, full, err := newOptimizer(q)
		if err != nil {
			t.Fatalf("iter %d: %v", iter, err)
		}
		if len(o.dp[full]) == 0 {
			t.Fatalf("iter %d: no plan", iter)
		}
		for _, p := range o.dp[full] {
			root := p.root
			if !provides(p.order, q.OrderBy) {
				root = &Node{Op: OpSort, Keys: q.OrderBy, Left: root}
			}
			got := evalNode(q, data, root)
			checkOrdered(t, q, got)
			if !multisetEqual(want, encodeRows(canonicalOrder(q, got))) {
				t.Fatalf("iter %d: plan %s differs from canonical semantics",
					iter, planFingerprint(p.root))
			}
		}
	}
}
