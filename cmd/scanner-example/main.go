package main

import (
	"fmt"
	"math"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
	"prescreen.local/ps-4b8cb17d70/pairprescreen/witness"
)

func main() {
	header := pairprescreen.PageHeader{
		Rows: math.MaxUint64,
		Left: pairprescreen.ColumnPage{
			Dictionary: []pairprescreen.NullInt64{
				{Value: 1, Valid: true},
				{Value: 2, Valid: true},
			},
			Frequencies: []uint64{math.MaxUint64 / 2, math.MaxUint64/2 + 1},
		},
		Right: pairprescreen.ColumnPage{
			Dictionary: []pairprescreen.NullInt64{
				{Valid: false},
				{Value: 1, Valid: true},
				{Value: 2, Valid: true},
			},
			Frequencies: []uint64{3, math.MaxUint64/2 - 2, math.MaxUint64 / 2},
		},
		JointBounds: []pairprescreen.JointBound{
			{
				LeftValue:  pairprescreen.NullInt64{Value: 1, Valid: true},
				RightValue: pairprescreen.NullInt64{Value: 1, Valid: true},
				Min:        7,
				Max:        math.MaxUint64,
			},
		},
	}

	predicate := pairprescreen.Or{
		Items: []pairprescreen.Pred{
			pairprescreen.Equal{
				Left:  pairprescreen.ColumnRef{Index: 0},
				Right: pairprescreen.ColumnRef{Index: 1},
			},
			pairprescreen.IsNull{
				Operand: pairprescreen.ColumnRef{Index: 1},
			},
		},
	}

	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		panic(err)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		panic(err)
	}

	fmt.Printf("rows=%d selected=[%d,%d]\n", result.Rows, result.MinSelected, result.MaxSelected)
	fmt.Printf("minimum sparse cells=%d maximum sparse cells=%d\n", len(result.MinTable), len(result.MaxTable))
}
