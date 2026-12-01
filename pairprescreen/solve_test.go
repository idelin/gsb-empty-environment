package pairprescreen_test

import (
	"math"
	"math/big"
	"testing"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
	"prescreen.local/ps-4b8cb17d70/pairprescreen/witness"
)

func value(number int64) pairprescreen.NullInt64 {
	return pairprescreen.NullInt64{Value: number, Valid: true}
}

func nullValue() pairprescreen.NullInt64 {
	return pairprescreen.NullInt64{}
}

func TestSmallPagesEnumerateActualPairings(t *testing.T) {
	headers := []pairprescreen.PageHeader{
		{
			Rows:  4,
			Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 3}},
			Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{2, 2}},
		},
		{
			Rows:  5,
			Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), nullValue()}, Frequencies: []uint64{2, 2, 1}},
			Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), nullValue()}, Frequencies: []uint64{3, 1, 1}},
			JointBounds: []pairprescreen.JointBound{
				{LeftValue: value(1), RightValue: value(1), Min: 1, Max: 2},
				{LeftValue: value(2), RightValue: nullValue(), Min: 0, Max: 0},
			},
		},
	}
	predicates := []pairprescreen.Pred{
		pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}},
		pairprescreen.LessThan{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}},
		pairprescreen.IsNull{Operand: pairprescreen.ColumnRef{Index: 1}},
		pairprescreen.Not{Inner: pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}}},
		pairprescreen.Or{
			Items: []pairprescreen.Pred{
				pairprescreen.LessThan{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.Constant{Value: value(2)}},
				pairprescreen.IsNull{Operand: pairprescreen.ColumnRef{Index: 0}},
			},
		},
	}

	for headerIndex, header := range headers {
		for predicateIndex, predicate := range predicates {
			result, err := pairprescreen.Solve(header, predicate)
			if err != nil {
				t.Fatalf("header %d predicate %d: %v", headerIndex, predicateIndex, err)
			}
			if err := witness.CheckFeasible(header, predicate, result); err != nil {
				t.Fatalf("header %d predicate %d witness: %v", headerIndex, predicateIndex, err)
			}
			minimum, maximum := enumerateExtrema(header, predicate)
			if result.MinSelected != minimum || result.MaxSelected != maximum {
				t.Fatalf("header %d predicate %d got [%d,%d], enumeration got [%d,%d]",
					headerIndex, predicateIndex, result.MinSelected, result.MaxSelected, minimum, maximum)
			}
		}
	}
}

func TestRandomSmallPagePropertyChecks(t *testing.T) {
	predicate := pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}}
	for seed := int64(1); seed <= 10; seed++ {
		header := randomSmallHeader(seed)
		result, err := pairprescreen.Solve(header, predicate)
		if err != nil {
			t.Fatalf("seed %d: %v", seed, err)
		}
		if err := witness.CheckFeasible(header, predicate, result); err != nil {
			t.Fatalf("seed %d witness: %v", seed, err)
		}
		minimum, maximum := enumerateExtrema(header, predicate)
		if result.MinSelected != minimum || result.MaxSelected != maximum {
			t.Fatalf("seed %d got [%d,%d], enumeration got [%d,%d]", seed, result.MinSelected, result.MaxSelected, minimum, maximum)
		}
	}
}

func randomSmallHeader(seed int64) pairprescreen.PageHeader {
	leftCount := 2 + int(seed%2)
	rightCount := 2 + int((seed/2)%2)
	leftValues := make([]pairprescreen.NullInt64, leftCount)
	rightValues := make([]pairprescreen.NullInt64, rightCount)
	for index := range leftValues {
		leftValues[index] = value(int64(index + 1))
	}
	for index := range rightValues {
		rightValues[index] = value(int64(index + 10))
	}
	rows := uint64(3 + seed%3)
	leftFrequencies := distribute(rows, leftCount, seed)
	rightFrequencies := distribute(rows, rightCount, seed+7)
	header := pairprescreen.PageHeader{
		Rows:        rows,
		Left:        pairprescreen.ColumnPage{Dictionary: leftValues, Frequencies: leftFrequencies},
		Right:       pairprescreen.ColumnPage{Dictionary: rightValues, Frequencies: rightFrequencies},
		JointBounds: nil,
	}
	if seed%3 == 0 {
		header.JointBounds = append(header.JointBounds, pairprescreen.JointBound{
			LeftValue:  leftValues[0],
			RightValue: rightValues[0],
			Min:        0,
			Max:        rows,
		})
	}
	return header
}

func distribute(total uint64, count int, seed int64) []uint64 {
	result := make([]uint64, count)
	remaining := total
	for index := 0; index < count-1; index++ {
		limit := remaining / uint64(count-index)
		if limit == 0 {
			continue
		}
		amount := uint64((seed + int64(index)*3) % int64(limit+1))
		result[index] = amount
		remaining -= amount
	}
	result[count-1] += remaining
	return result
}

func enumerateExtrema(header pairprescreen.PageHeader, predicate pairprescreen.Pred) (uint64, uint64) {
	leftCount := len(header.Left.Dictionary)
	rightCount := len(header.Right.Dictionary)
	matrix := make([][]uint64, leftCount)
	for left := range matrix {
		matrix[left] = make([]uint64, rightCount)
	}
	bounds := make([][2]uint64, leftCount*rightCount)
	for index := range bounds {
		bounds[index] = [2]uint64{0, header.Rows}
	}
	for _, bound := range header.JointBounds {
		left := dictionaryIndex(header.Left.Dictionary, bound.LeftValue)
		right := dictionaryIndex(header.Right.Dictionary, bound.RightValue)
		index := left*rightCount + right
		if bound.Min > bounds[index][0] {
			bounds[index][0] = bound.Min
		}
		if bound.Max < bounds[index][1] {
			bounds[index][1] = bound.Max
		}
	}

	minimum, maximum := header.Rows, uint64(0)
	var enumerate func(int)
	enumerate = func(cell int) {
		if cell == leftCount*rightCount {
			if !marginsMatch(header, matrix) {
				return
			}
			selected := countSelected(header, matrix, predicate)
			if selected < minimum {
				minimum = selected
			}
			if selected > maximum {
				maximum = selected
			}
			return
		}
		left := cell / rightCount
		right := cell % rightCount
		for count := bounds[cell][0]; count <= bounds[cell][1]; count++ {
			matrix[left][right] = count
			enumerate(cell + 1)
		}
	}
	enumerate(0)
	return minimum, maximum
}

func marginsMatch(header pairprescreen.PageHeader, matrix [][]uint64) bool {
	for left := range header.Left.Frequencies {
		sum := uint64(0)
		for right := range header.Right.Frequencies {
			sum += matrix[left][right]
		}
		if sum != header.Left.Frequencies[left] {
			return false
		}
	}
	for right := range header.Right.Frequencies {
		sum := uint64(0)
		for left := range header.Left.Frequencies {
			sum += matrix[left][right]
		}
		if sum != header.Right.Frequencies[right] {
			return false
		}
	}
	return true
}

func countSelected(header pairprescreen.PageHeader, matrix [][]uint64, predicate pairprescreen.Pred) uint64 {
	total := uint64(0)
	for left := range matrix {
		for right := range matrix[left] {
			if testTruth(predicate, header.Left.Dictionary[left], header.Right.Dictionary[right]) {
				total += matrix[left][right]
			}
		}
	}
	return total
}

func dictionaryIndex(values []pairprescreen.NullInt64, target pairprescreen.NullInt64) int {
	for index, value := range values {
		if value == target {
			return index
		}
	}
	panic("dictionary value not found")
}

type testTrilean int

const (
	testUnknown testTrilean = iota
	testFalse
	testTrue
)

func testTruth(predicate pairprescreen.Pred, left, right pairprescreen.NullInt64) bool {
	return testEvaluate(predicate, left, right) == testTrue
}

func testEvaluate(predicate pairprescreen.Pred, left, right pairprescreen.NullInt64) testTrilean {
	switch node := predicate.(type) {
	case pairprescreen.And:
		result := testTrue
		for _, item := range node.Items {
			value := testEvaluate(item, left, right)
			if value == testFalse {
				return testFalse
			}
			if value == testUnknown {
				result = testUnknown
			}
		}
		return result
	case pairprescreen.Or:
		result := testFalse
		for _, item := range node.Items {
			value := testEvaluate(item, left, right)
			if value == testTrue {
				return testTrue
			}
			if value == testUnknown {
				result = testUnknown
			}
		}
		return result
	case pairprescreen.Not:
		value := testEvaluate(node.Inner, left, right)
		if value == testTrue {
			return testFalse
		}
		if value == testFalse {
			return testTrue
		}
		return testUnknown
	case pairprescreen.Equal:
		return testCompare(node.Left, node.Right, left, right, true)
	case pairprescreen.LessThan:
		return testCompare(node.Left, node.Right, left, right, false)
	case pairprescreen.IsNull:
		if testOperand(node.Operand, left, right).Valid {
			return testFalse
		}
		return testTrue
	default:
		return testUnknown
	}
}

func testCompare(leftOperand, rightOperand pairprescreen.Operand, left, right pairprescreen.NullInt64, equality bool) testTrilean {
	leftValue := testOperand(leftOperand, left, right)
	rightValue := testOperand(rightOperand, left, right)
	if !leftValue.Valid || !rightValue.Valid {
		return testUnknown
	}
	if equality {
		if leftValue.Value == rightValue.Value {
			return testTrue
		}
		return testFalse
	}
	if leftValue.Value < rightValue.Value {
		return testTrue
	}
	return testFalse
}

func testOperand(operand pairprescreen.Operand, left, right pairprescreen.NullInt64) pairprescreen.NullInt64 {
	switch node := operand.(type) {
	case pairprescreen.ColumnRef:
		if node.Index == 0 {
			return left
		}
		return right
	case pairprescreen.Constant:
		return node.Value
	default:
		return pairprescreen.NullInt64{}
	}
}

func TestJointLowerBoundForcesFilter(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows:  4,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{2, 2}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{2, 2}},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(1), RightValue: value(1), Min: 1, Max: 4},
		},
	}
	predicate := pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if result.MinSelected != 2 || result.MaxSelected != 4 {
		t.Fatalf("got [%d,%d], want [2,4]", result.MinSelected, result.MaxSelected)
	}
	unconstrained := header
	unconstrained.JointBounds = nil
	plain, err := pairprescreen.Solve(unconstrained, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if plain.MinSelected != 0 {
		t.Fatalf("same margins without joint lower bound have minimum %d, want 0", plain.MinSelected)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}
}

func TestOnlyGlobalSupplyDemandConflict(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows:  2,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 1}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 1}},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(1), RightValue: value(2), Min: 0, Max: 0},
			{LeftValue: value(2), RightValue: value(2), Min: 0, Max: 0},
		},
	}
	predicate := pairprescreen.LessThan{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.Constant{Value: value(10)}}
	_, err := pairprescreen.Solve(header, predicate)
	infeasible, ok := err.(*pairprescreen.Infeasibility)
	if !ok {
		t.Fatalf("got %v, want infeasibility", err)
	}
	if infeasible.Kind != "residual-cut" || infeasible.Proof == nil {
		t.Fatalf("got %#v, want residual cut proof", infeasible)
	}
	if err := witness.CheckInfeasible(header, predicate, err); err != nil {
		t.Fatal(err)
	}
}

func TestOptimalPairingRequiresRerouting(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows:  3,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), value(3)}, Frequencies: []uint64{1, 1, 1}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), value(3)}, Frequencies: []uint64{1, 1, 1}},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(3), RightValue: value(1), Min: 0, Max: 0},
			{LeftValue: value(3), RightValue: value(2), Min: 0, Max: 0},
			{LeftValue: value(1), RightValue: value(3), Min: 0, Max: 0},
			{LeftValue: value(2), RightValue: value(3), Min: 0, Max: 0},
		},
	}
	predicate := pairprescreen.Or{
		Items: []pairprescreen.Pred{
			pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.Constant{Value: value(1)}},
			pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 1}, Right: pairprescreen.Constant{Value: value(2)}},
		},
	}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if result.MinSelected != 1 || result.MaxSelected != 2 {
		t.Fatalf("got [%d,%d], want [1,2]", result.MinSelected, result.MaxSelected)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}
	minimum, maximum := enumerateExtrema(header, predicate)
	if minimum != 1 || maximum != 2 {
		t.Fatalf("enumeration got [%d,%d], want [1,2]", minimum, maximum)
	}
}

func TestNullBeneathNot(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows:  2,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), nullValue()}, Frequencies: []uint64{1, 0, 1}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2), nullValue()}, Frequencies: []uint64{0, 1, 1}},
	}
	predicate := pairprescreen.Not{
		Inner: pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}},
	}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if result.MinSelected != 0 || result.MaxSelected != 1 {
		t.Fatalf("got [%d,%d], want [0,1]", result.MinSelected, result.MaxSelected)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}
}

func TestUint64LimitWithoutRowExpansion(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows: math.MaxUint64,
		Left: pairprescreen.ColumnPage{
			Dictionary:  []pairprescreen.NullInt64{value(1), value(2)},
			Frequencies: []uint64{math.MaxUint64 / 2, math.MaxUint64/2 + 1},
		},
		Right: pairprescreen.ColumnPage{
			Dictionary:  []pairprescreen.NullInt64{value(1), value(2)},
			Frequencies: []uint64{math.MaxUint64 / 2, math.MaxUint64/2 + 1},
		},
	}
	predicate := pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if result.MinSelected != 1 || result.MaxSelected != math.MaxUint64 {
		t.Fatalf("got [%d,%d], want [1,%d]", result.MinSelected, result.MaxSelected, uint64(math.MaxUint64))
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}
}

func TestZeroRowsAndIntersectedBounds(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows:  0,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1)}, Frequencies: []uint64{0}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1)}, Frequencies: []uint64{0}},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(1), RightValue: value(1), Min: 0, Max: 0},
			{LeftValue: value(1), RightValue: value(1), Min: 0, Max: 0},
		},
	}
	predicate := pairprescreen.IsNull{Operand: pairprescreen.ColumnRef{Index: 0}}
	result, err := pairprescreen.Solve(header, predicate)
	if err != nil {
		t.Fatal(err)
	}
	if result.MinSelected != 0 || result.MaxSelected != 0 || len(result.MinTable) != 0 || len(result.MaxTable) != 0 {
		t.Fatalf("unexpected zero-row result: %+v", result)
	}
	if err := witness.CheckFeasible(header, predicate, result); err != nil {
		t.Fatal(err)
	}

	intersected := pairprescreen.PageHeader{
		Rows:  2,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 1}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 1}},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(1), RightValue: value(1), Min: 0, Max: 1},
			{LeftValue: value(1), RightValue: value(1), Min: 1, Max: 2},
		},
	}
	equal := pairprescreen.Equal{Left: pairprescreen.ColumnRef{Index: 0}, Right: pairprescreen.ColumnRef{Index: 1}}
	forced, err := pairprescreen.Solve(intersected, equal)
	if err != nil {
		t.Fatal(err)
	}
	if forced.MinSelected != 2 || forced.MaxSelected != 2 {
		t.Fatalf("intersected bounds got [%d,%d], want [2,2]", forced.MinSelected, forced.MaxSelected)
	}
	if err := witness.CheckFeasible(intersected, equal, forced); err != nil {
		t.Fatal(err)
	}
}

func TestInfeasibleIntersectionAndLowerMargin(t *testing.T) {
	base := pairprescreen.PageHeader{
		Rows:  2,
		Left:  pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1)}, Frequencies: []uint64{2}},
		Right: pairprescreen.ColumnPage{Dictionary: []pairprescreen.NullInt64{value(1), value(2)}, Frequencies: []uint64{1, 1}},
	}
	predicate := pairprescreen.IsNull{Operand: pairprescreen.ColumnRef{Index: 0}}

	emptyIntersection := base
	emptyIntersection.JointBounds = []pairprescreen.JointBound{
		{LeftValue: value(1), RightValue: value(1), Min: 0, Max: 1},
		{LeftValue: value(1), RightValue: value(1), Min: 2, Max: 2},
	}
	_, err := pairprescreen.Solve(emptyIntersection, predicate)
	infeasible, ok := err.(*pairprescreen.Infeasibility)
	if !ok || infeasible.Kind != "empty-intersection" {
		t.Fatalf("got %v, want empty-intersection", err)
	}
	if err := witness.CheckInfeasible(emptyIntersection, predicate, err); err != nil {
		t.Fatal(err)
	}

	lowerMargin := base
	lowerMargin.JointBounds = []pairprescreen.JointBound{
		{LeftValue: value(1), RightValue: value(1), Min: 2, Max: 2},
		{LeftValue: value(1), RightValue: value(2), Min: 1, Max: 2},
	}
	_, err = pairprescreen.Solve(lowerMargin, predicate)
	infeasible, ok = err.(*pairprescreen.Infeasibility)
	if !ok || infeasible.Kind != "lower-exceeds-margin" {
		t.Fatalf("got %v, want lower-exceeds-margin", err)
	}
	if err := witness.CheckInfeasible(lowerMargin, predicate, err); err != nil {
		t.Fatal(err)
	}
}

func TestMaxUint64ResidualCutProof(t *testing.T) {
	header := pairprescreen.PageHeader{
		Rows: math.MaxUint64,
		Left: pairprescreen.ColumnPage{
			Dictionary:  []pairprescreen.NullInt64{value(1), value(2)},
			Frequencies: []uint64{math.MaxUint64 / 2, math.MaxUint64/2 + 1},
		},
		Right: pairprescreen.ColumnPage{
			Dictionary:  []pairprescreen.NullInt64{value(1), value(2)},
			Frequencies: []uint64{math.MaxUint64 / 2, math.MaxUint64/2 + 1},
		},
		JointBounds: []pairprescreen.JointBound{
			{LeftValue: value(1), RightValue: value(2), Min: 0, Max: 0},
			{LeftValue: value(2), RightValue: value(2), Min: 0, Max: 0},
		},
	}
	predicate := pairprescreen.IsNull{Operand: pairprescreen.ColumnRef{Index: 0}}
	_, err := pairprescreen.Solve(header, predicate)
	infeasible, ok := err.(*pairprescreen.Infeasibility)
	if !ok || infeasible.Kind != "residual-cut" || infeasible.Proof == nil {
		t.Fatalf("got %v, want residual-cut proof", err)
	}
	if infeasible.Proof.ResidualTotal.Cmp(new(big.Int).SetUint64(math.MaxUint64)) != 0 {
		t.Fatalf("residual total %s does not equal MaxUint64", infeasible.Proof.ResidualTotal.String())
	}
	if err := witness.CheckInfeasible(header, predicate, err); err != nil {
		t.Fatal(err)
	}
}
