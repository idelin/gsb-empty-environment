package pairprescreen_test

import (
	"math"
	"testing"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
	"prescreen.local/ps-4b8cb17d70/pairprescreen/witness"
)

func TestFortyEightByFortyEightMaxUint64(t *testing.T) {
	const count = 48
	values := make([]pairprescreen.NullInt64, count)
	frequencies := make([]uint64, count)
	for index := range values {
		values[index] = value(int64(index + 1))
		if index < count-1 {
			frequencies[index] = math.MaxUint64 / count
		}
	}
	frequencies[count-1] = math.MaxUint64 - (math.MaxUint64/count)*(count-1)

	header := pairprescreen.PageHeader{
		Rows:        math.MaxUint64,
		Left:        pairprescreen.ColumnPage{Dictionary: values, Frequencies: append([]uint64(nil), frequencies...)},
		Right:       pairprescreen.ColumnPage{Dictionary: append([]pairprescreen.NullInt64(nil), values...), Frequencies: append([]uint64(nil), frequencies...)},
		JointBounds: make([]pairprescreen.JointBound, 0, count),
	}
	for index := 0; index < count; index += 2 {
		header.JointBounds = append(header.JointBounds, pairprescreen.JointBound{
			LeftValue:  values[index],
			RightValue: values[index],
			Min:        math.MaxUint64 / 128,
			Max:        math.MaxUint64,
		})
	}
	predicate := pairprescreen.LessThan{
		Left:  pairprescreen.ColumnRef{Index: 0},
		Right: pairprescreen.ColumnRef{Index: 1},
	}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}
	if result.Rows != math.MaxUint64 || len(result.MinTable) > count*count || len(result.MaxTable) > count*count {
		t.Fatalf("unexpected stress result: %+v", result)
	}
}
