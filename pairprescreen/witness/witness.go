package witness

import (
	"fmt"
	"math/big"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
)

type boundSpec struct {
	min *big.Int
	max *big.Int
}

type key struct {
	left  int
	right int
}

func CheckFeasible(header pairprescreen.PageHeader, predicate pairprescreen.Pred, result *pairprescreen.Result) error {
	if result == nil {
		return fmt.Errorf("result is nil")
	}
	if result.Rows != header.Rows {
		return fmt.Errorf("result rows %d does not match header rows %d", result.Rows, header.Rows)
	}
	if err := validateHeader(header); err != nil {
		return err
	}
	if err := validatePredicate(predicate); err != nil {
		return err
	}
	leftIndex := indexValues(header.Left.Dictionary)
	rightIndex := indexValues(header.Right.Dictionary)
	bounds, err := intersectBounds(header, leftIndex, rightIndex)
	if err != nil {
		return err
	}
	if err := checkTable(header, bounds, result.MinTable, result.MinSelected, predicate); err != nil {
		return fmt.Errorf("minimum table: %w", err)
	}
	if err := checkTable(header, bounds, result.MaxTable, result.MaxSelected, predicate); err != nil {
		return fmt.Errorf("maximum table: %w", err)
	}
	if result.MinSelected > result.MaxSelected {
		return fmt.Errorf("minimum selected %d exceeds maximum selected %d", result.MinSelected, result.MaxSelected)
	}
	return nil
}

func CheckInfeasible(header pairprescreen.PageHeader, predicate pairprescreen.Pred, infeasible error) error {
	if err := validateHeader(header); err != nil {
		return err
	}
	if err := validatePredicate(predicate); err != nil {
		return err
	}
	typed, ok := infeasible.(*pairprescreen.Infeasibility)
	if !ok {
		return fmt.Errorf("error is not *pairprescreen.Infeasibility")
	}
	leftIndex := indexValues(header.Left.Dictionary)
	rightIndex := indexValues(header.Right.Dictionary)
	bounds, err := intersectBounds(header, leftIndex, rightIndex)
	if err != nil {
		if typed.Kind == "empty-intersection" {
			return nil
		}
		return err
	}

	switch typed.Kind {
	case "empty-intersection":
		return fmt.Errorf("no empty bound intersection exists")
	case "lower-exceeds-margin":
		return checkLowerMargin(header, bounds)
	case "residual-cut":
		return checkCut(header, bounds, typed)
	default:
		return fmt.Errorf("unknown infeasibility kind %q", typed.Kind)
	}
}

func validateHeader(header pairprescreen.PageHeader) error {
	if len(header.Left.Dictionary) > 48 || len(header.Right.Dictionary) > 48 {
		return fmt.Errorf("dictionary exceeds 48 entries")
	}
	if len(header.Left.Dictionary) != len(header.Left.Frequencies) ||
		len(header.Right.Dictionary) != len(header.Right.Frequencies) {
		return fmt.Errorf("dictionary and frequency lengths differ")
	}
	rows := new(big.Int).SetUint64(header.Rows)
	if err := validateColumn(header.Left, "left", rows); err != nil {
		return err
	}
	return validateColumn(header.Right, "right", rows)
}

func validateColumn(column pairprescreen.ColumnPage, name string, rows *big.Int) error {
	seen := make(map[pairprescreen.NullInt64]bool)
	sum := new(big.Int)
	for index, value := range column.Dictionary {
		if seen[value] {
			return fmt.Errorf("%s column has duplicate dictionary value", name)
		}
		seen[value] = true
		sum.Add(sum, new(big.Int).SetUint64(column.Frequencies[index]))
	}
	if sum.Cmp(rows) != 0 {
		return fmt.Errorf("%s frequency sum %s does not equal rows %s", name, sum.String(), rows.String())
	}
	return nil
}

func indexValues(values []pairprescreen.NullInt64) map[pairprescreen.NullInt64]int {
	index := make(map[pairprescreen.NullInt64]int, len(values))
	for position, value := range values {
		index[value] = position
	}
	return index
}

func intersectBounds(header pairprescreen.PageHeader, leftIndex, rightIndex map[pairprescreen.NullInt64]int) (map[key]boundSpec, error) {
	rows := new(big.Int).SetUint64(header.Rows)
	result := make(map[key]boundSpec)
	for _, item := range header.JointBounds {
		left, leftOK := leftIndex[item.LeftValue]
		right, rightOK := rightIndex[item.RightValue]
		if !leftOK || !rightOK {
			return nil, fmt.Errorf("joint bound references unknown dictionary value")
		}
		if item.Max < item.Min {
			return nil, fmt.Errorf("local joint bound has max below min")
		}
		itemKey := key{left: left, right: right}
		lower := new(big.Int).SetUint64(item.Min)
		upper := minBig(new(big.Int).SetUint64(item.Max), rows)
		if existing, ok := result[itemKey]; ok {
			if lower.Cmp(existing.min) > 0 {
				existing.min = new(big.Int).Set(lower)
			}
			if upper.Cmp(existing.max) < 0 {
				existing.max = new(big.Int).Set(upper)
			}
			result[itemKey] = existing
		} else {
			result[itemKey] = boundSpec{min: lower, max: upper}
		}
	}
	for itemKey, item := range result {
		if item.min.Cmp(item.max) > 0 {
			return result, fmt.Errorf("empty intersection at cell %v", itemKey)
		}
	}
	return result, nil
}

func minBig(left, right *big.Int) *big.Int {
	if left.Cmp(right) <= 0 {
		return new(big.Int).Set(left)
	}
	return new(big.Int).Set(right)
}
