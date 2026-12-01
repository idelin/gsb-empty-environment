package witness

import (
	"fmt"
	"math/big"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
)

func checkTable(header pairprescreen.PageHeader, bounds map[key]boundSpec, table []pairprescreen.SparseJointCount, selected uint64, predicate pairprescreen.Pred) error {
	leftIndex := indexValues(header.Left.Dictionary)
	rightIndex := indexValues(header.Right.Dictionary)
	counts := make(map[key]*big.Int)
	trueCount := new(big.Int)
	for _, entry := range table {
		left, leftOK := leftIndex[entry.LeftValue]
		right, rightOK := rightIndex[entry.RightValue]
		if !leftOK || !rightOK {
			return fmt.Errorf("table contains unknown dictionary pair")
		}
		entryKey := key{left: left, right: right}
		if counts[entryKey] != nil {
			return fmt.Errorf("table contains duplicate sparse pair")
		}
		count := new(big.Int).SetUint64(entry.Count)
		counts[entryKey] = count
		bound, ok := bounds[entryKey]
		if !ok {
			bound = boundSpec{min: new(big.Int), max: new(big.Int).SetUint64(header.Rows)}
		}
		if count.Cmp(bound.min) < 0 || count.Cmp(bound.max) > 0 {
			return fmt.Errorf("cell %v count outside intersected bound", entryKey)
		}
		if truth(predicate, entry.LeftValue, entry.RightValue) {
			trueCount.Add(trueCount, count)
		}
	}
	for entryKey, bound := range bounds {
		if counts[entryKey] == nil && bound.min.Sign() > 0 {
			return fmt.Errorf("cell %v omits required positive lower bound", entryKey)
		}
	}

	leftTotals := zeroBigs(len(header.Left.Dictionary))
	rightTotals := zeroBigs(len(header.Right.Dictionary))
	total := new(big.Int)
	for entryKey, count := range counts {
		leftTotals[entryKey.left].Add(leftTotals[entryKey.left], count)
		rightTotals[entryKey.right].Add(rightTotals[entryKey.right], count)
		total.Add(total, count)
	}
	rows := new(big.Int).SetUint64(header.Rows)
	if total.Cmp(rows) != 0 {
		return fmt.Errorf("table total %s does not equal rows %s", total.String(), rows.String())
	}
	for index := range leftTotals {
		margin := new(big.Int).SetUint64(header.Left.Frequencies[index])
		if leftTotals[index].Cmp(margin) != 0 {
			return fmt.Errorf("left margin mismatch at index %d", index)
		}
	}
	for index := range rightTotals {
		margin := new(big.Int).SetUint64(header.Right.Frequencies[index])
		if rightTotals[index].Cmp(margin) != 0 {
			return fmt.Errorf("right margin mismatch at index %d", index)
		}
	}
	if trueCount.Cmp(new(big.Int).SetUint64(selected)) != 0 {
		return fmt.Errorf("selected count %d does not equal true table count %s", selected, trueCount.String())
	}
	return nil
}

func checkLowerMargin(header pairprescreen.PageHeader, bounds map[key]boundSpec) error {
	leftSums := zeroBigs(len(header.Left.Dictionary))
	rightSums := zeroBigs(len(header.Right.Dictionary))
	for entryKey, bound := range bounds {
		leftSums[entryKey.left].Add(leftSums[entryKey.left], bound.min)
		rightSums[entryKey.right].Add(rightSums[entryKey.right], bound.min)
	}
	for index, sum := range leftSums {
		margin := new(big.Int).SetUint64(header.Left.Frequencies[index])
		if sum.Cmp(margin) > 0 {
			return nil
		}
	}
	for index, sum := range rightSums {
		margin := new(big.Int).SetUint64(header.Right.Frequencies[index])
		if sum.Cmp(margin) > 0 {
			return nil
		}
	}
	return fmt.Errorf("claimed lower-margin infeasibility has no violating margin")
}

func zeroBigs(count int) []*big.Int {
	result := make([]*big.Int, count)
	for index := range result {
		result[index] = new(big.Int)
	}
	return result
}
