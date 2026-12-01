package witness

import (
	"fmt"
	"math/big"

	"prescreen.local/ps-4b8cb17d70/pairprescreen"
)

func checkCut(header pairprescreen.PageHeader, bounds map[key]boundSpec, typed *pairprescreen.Infeasibility) error {
	if typed.Proof == nil {
		return fmt.Errorf("missing cut proof")
	}
	proof := typed.Proof
	if proof.Required == nil || proof.CutCapacity == nil {
		return fmt.Errorf("proof contains nil big integer")
	}
	leftCount := len(header.Left.Dictionary)
	rightCount := len(header.Right.Dictionary)
	leftSource, err := sourceSet(proof.SourceSideLeft, leftCount)
	if err != nil {
		return err
	}
	rightSource, err := sourceSet(proof.SourceSideRight, rightCount)
	if err != nil {
		return err
	}

	leftLowerSums := zeroBigs(leftCount)
	rightLowerSums := zeroBigs(rightCount)
	for left := 0; left < leftCount; left++ {
		for right := 0; right < rightCount; right++ {
			bound := cellBound(bounds, left, right, header.Rows)
			leftLowerSums[left].Add(leftLowerSums[left], bound.min)
			rightLowerSums[right].Add(rightLowerSums[right], bound.min)
		}
	}

	residualLeft := zeroBigs(leftCount)
	residualRight := zeroBigs(rightCount)
	residualTotal := new(big.Int)
	for index := range residualLeft {
		margin := new(big.Int).SetUint64(header.Left.Frequencies[index])
		residualLeft[index].Sub(margin, leftLowerSums[index])
		if residualLeft[index].Sign() < 0 {
			return fmt.Errorf("left lower bounds exceed margin at index %d", index)
		}
		residualTotal.Add(residualTotal, residualLeft[index])
	}
	rightTotal := new(big.Int)
	for index := range residualRight {
		margin := new(big.Int).SetUint64(header.Right.Frequencies[index])
		residualRight[index].Sub(margin, rightLowerSums[index])
		if residualRight[index].Sign() < 0 {
			return fmt.Errorf("right lower bounds exceed margin at index %d", index)
		}
		rightTotal.Add(rightTotal, residualRight[index])
	}
	if residualTotal.Cmp(rightTotal) != 0 {
		return fmt.Errorf("residual left total %s differs from residual right total %s", residualTotal.String(), rightTotal.String())
	}
	if proof.ResidualTotal == nil {
		return fmt.Errorf("proof residual total is nil")
	}
	if proof.ResidualTotal.Cmp(residualTotal) != 0 {
		return fmt.Errorf("proof residual total %s differs from recomputed %s", proof.ResidualTotal.String(), residualTotal.String())
	}
	if proof.Required.Cmp(residualTotal) != 0 {
		return fmt.Errorf("proof required flow does not equal residual total")
	}

	capacity := new(big.Int)
	for left, included := range leftSource {
		if included {
			capacity.Add(capacity, residualLeft[left])
		}
	}
	for left := 0; left < leftCount; left++ {
		if !leftSource[left] {
			continue
		}
		for right := 0; right < rightCount; right++ {
			if rightSource[right] {
				continue
			}
			bound := cellBound(bounds, left, right, header.Rows)
			residualUpper := new(big.Int).Sub(bound.max, bound.min)
			capacity.Add(capacity, residualUpper)
		}
	}
	if capacity.Cmp(proof.CutCapacity) != 0 {
		return fmt.Errorf("recomputed cut capacity %s differs from proof %s", capacity.String(), proof.CutCapacity.String())
	}
	if capacity.Cmp(residualTotal) >= 0 {
		return fmt.Errorf("cut capacity %s does not prove infeasibility against required %s", capacity.String(), residualTotal.String())
	}
	return nil
}

func sourceSet(indices []int, count int) (map[int]bool, error) {
	result := make(map[int]bool, len(indices))
	for _, index := range indices {
		if index < 0 || index >= count {
			return nil, fmt.Errorf("proof index %d outside dictionary range [0,%d)", index, count)
		}
		if result[index] {
			return nil, fmt.Errorf("proof contains duplicate index %d", index)
		}
		result[index] = true
	}
	return result, nil
}

func cellBound(bounds map[key]boundSpec, left, right int, rows uint64) boundSpec {
	if bound, ok := bounds[key{left: left, right: right}]; ok {
		return bound
	}
	return boundSpec{
		min: new(big.Int),
		max: new(big.Int).SetUint64(rows),
	}
}
