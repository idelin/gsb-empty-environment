package optimizer_test

import (
	"fmt"

	"prescreen.local/ps-0d97b09c3e/optimizer"
)

// Optimize a three-table query with one left outer join and an ORDER BY
// clause, and print the chosen physical plan.
func ExampleOptimize() {
	q := &optimizer.Query{
		Tables: []optimizer.Table{
			{Name: "orders", Rows: 10000, Columns: []optimizer.Column{
				{Name: "cust", NDV: 1000}, {Name: "amount", NDV: 5000}}},
			{Name: "customers", Rows: 1000, Columns: []optimizer.Column{
				{Name: "id", NDV: 1000}, {Name: "region", NDV: 20}}},
			{Name: "regions", Rows: 20, Columns: []optimizer.Column{
				{Name: "id", NDV: 20}, {Name: "name", NDV: 20}}},
		},
		Joins: []optimizer.JoinEdge{
			{Type: optimizer.Inner, Left: []int{0}, Right: []int{1},
				Preds: []optimizer.JoinPred{{
					Left:  optimizer.ColumnRef{Table: 0, Column: 0},
					Right: optimizer.ColumnRef{Table: 1, Column: 0},
					Op:    optimizer.PredEq,
				}}},
			{Type: optimizer.LeftOuter, Left: []int{0, 1}, Right: []int{2},
				Preds: []optimizer.JoinPred{{
					Left:  optimizer.ColumnRef{Table: 1, Column: 1},
					Right: optimizer.ColumnRef{Table: 2, Column: 0},
					Op:    optimizer.PredEq,
				}}},
		},
		OrderBy:   []optimizer.ColumnRef{{Table: 0, Column: 0}},
		MemTuples: 100000,
	}
	plan, err := optimizer.Optimize(q)
	if err != nil {
		panic(err)
	}
	fmt.Print(plan)
	// Output:
	// Sort [t0.c0] (card=10000.0 cost=174917.1)
	//   HashJoin j1 build=right (card=10000.0 cost=32040.0)
	//     HashJoin j0 build=right (card=10000.0 cost=22000.0)
	//       Scan t0 (card=10000.0 cost=10000.0)
	//       Scan t1 (card=1000.0 cost=1000.0)
	//     Scan t2 (card=20.0 cost=20.0)
	// cost=174917.1 rows=10000.0
}
