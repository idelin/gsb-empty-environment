package pairprescreen

import (
	"fmt"
	"math/big"
	"sort"
)

type matrixKey struct {
	left  int
	right int
}

type cellSpec struct {
	left   int
	right  int
	lower  *big.Int
	upper  *big.Int
	isTrue bool
}

func Solve(header PageHeader, predicate Pred) (*Result, error) {
	if err := validatePredicate(predicate); err != nil {
		return nil, err
	}
	leftValues, leftIndex, err := validateColumn(header.Left, "left", header.Rows)
	if err != nil {
		return nil, err
	}
	rightValues, rightIndex, err := validateColumn(header.Right, "right", header.Rows)
	if err != nil {
		return nil, err
	}

	rows := new(big.Int).SetUint64(header.Rows)
	cells, err := buildCells(header, leftIndex, rightIndex, rows, leftValues, rightValues, predicate)
	if err != nil {
		return nil, err
	}

	leftLowerSums, rightLowerSums, residualLeft, residualRight, residualTotal, lowerTrue := lowerTotals(
		cells,
		header.Left.Frequencies,
		header.Right.Frequencies,
	)
	if err := checkLowerMargins(leftLowerSums, rightLowerSums, header.Left.Frequencies, header.Right.Frequencies); err != nil {
		return nil, err
	}

	source := 0
	leftStart := 1
	rightStart := leftStart + len(leftValues)
	sink := rightStart + len(rightValues)
	nodeCount := sink + 1
	network := newFlowNetwork(nodeCount)
	for left := range residualLeft {
		network.addEdge(source, leftStart+left, residualLeft[left], 0)
	}
	edgeLocations := make([][2]int, len(cells))
	for index, cell := range cells {
		residualUpper := new(big.Int).Sub(cell.upper, cell.lower)
		from := leftStart + cell.left
		to := rightStart + cell.right
		edgeLocations[index] = [2]int{from, network.addEdge(from, to, residualUpper, 0)}
	}
	for right := range residualRight {
		network.addEdge(rightStart+right, sink, residualRight[right], 0)
	}

	maximum := network.maxFlow(source, sink, residualTotal)
	if maximum.Cmp(residualTotal) < 0 {
		sourceSide := reachableFromUnsaturatedSourceEdges(network, source, leftStart, rightStart)
		return nil, &Infeasibility{
			Kind:   kindResidualCut,
			Reason: "residual transportation network cannot satisfy remaining row and column frequencies",
			Proof:  buildCutProof(sourceSide, leftStart, rightStart, residualLeft, residualRight, cells, residualTotal),
		}
	}

	costEdges := make([]costEdge, len(cells))
	for index, cell := range cells {
		residualUpper := new(big.Int).Sub(cell.upper, cell.lower)
		costEdges[index] = costEdge{
			from: leftStart + cell.left,
			to:   rightStart + cell.right,
			cap:  residualUpper,
			cost: boolCost(cell.isTrue, false),
		}
	}
	costEdges = append(costEdges, terminalCostEdges(source, sink, leftStart, rightStart, residualLeft, residualRight)...)
	_, minFlows, minCost := minCostFlow(nodeCount, source, sink, costEdges, residualTotal)
	if minCost == nil {
		return nil, fmt.Errorf("internal error: minimum-cost flow disappeared after feasibility")
	}
	for index := range costEdges {
		if index < len(cells) {
			costEdges[index].cost = boolCost(cells[index].isTrue, true)
			costEdges[index].cap = new(big.Int).Sub(cells[index].upper, cells[index].lower)
		}
	}
	costEdges = append(costEdges[:len(cells)], terminalCostEdges(source, sink, leftStart, rightStart, residualLeft, residualRight)...)
	_, maxFlows, maxCost := minCostFlow(nodeCount, source, sink, costEdges, residualTotal)
	if maxCost == nil {
		return nil, fmt.Errorf("internal error: maximum-cost flow disappeared after feasibility")
	}

	minSelected := new(big.Int).Set(lowerTrue)
	minSelected.Add(minSelected, minCost)
	maxSelected := new(big.Int).Set(lowerTrue)
	residualTotalForSelection := new(big.Int).Set(residualTotal)
	maxSelected.Add(maxSelected, residualTotalForSelection.Sub(residualTotalForSelection, maxCost))

	return &Result{
		Rows:        header.Rows,
		MinSelected: minSelected.Uint64(),
		MaxSelected: maxSelected.Uint64(),
		MinTable:    sparseTable(cells, minFlows, leftValues, rightValues),
		MaxTable:    sparseTable(cells, maxFlows, leftValues, rightValues),
	}, nil
}

func terminalCostEdges(source, sink, leftStart, rightStart int, residualLeft, residualRight []*big.Int) []costEdge {
	items := make([]costEdge, 0, len(residualLeft)+len(residualRight))
	for left := range residualLeft {
		items = append(items, costEdge{
			from: source,
			to:   leftStart + left,
			cap:  new(big.Int).Set(residualLeft[left]),
			cost: 0,
		})
	}
	for right := range residualRight {
		items = append(items, costEdge{
			from: rightStart + right,
			to:   sink,
			cap:  new(big.Int).Set(residualRight[right]),
			cost: 0,
		})
	}
	return items
}

func validateColumn(column ColumnPage, name string, rows uint64) ([]NullInt64, map[NullInt64]int, error) {
	if len(column.Dictionary) > maxDictionaryEntries {
		return nil, nil, fmt.Errorf("%s dictionary has %d entries, maximum is %d", name, len(column.Dictionary), maxDictionaryEntries)
	}
	if len(column.Dictionary) != len(column.Frequencies) {
		return nil, nil, fmt.Errorf("%s dictionary length %d does not match frequencies length %d", name, len(column.Dictionary), len(column.Frequencies))
	}
	index := make(map[NullInt64]int, len(column.Dictionary))
	sum := new(big.Int)
	for position, value := range column.Dictionary {
		if _, exists := index[value]; exists {
			return nil, nil, fmt.Errorf("%s dictionary contains duplicate value %v", name, value)
		}
		index[value] = position
		sum.Add(sum, new(big.Int).SetUint64(column.Frequencies[position]))
	}
	if sum.Cmp(new(big.Int).SetUint64(rows)) != 0 {
		return nil, nil, fmt.Errorf("%s frequencies sum to %s, expected %d", name, sum.String(), rows)
	}
	return append([]NullInt64(nil), column.Dictionary...), index, nil
}

func buildCells(header PageHeader, leftIndex, rightIndex map[NullInt64]int, rows *big.Int, leftValues, rightValues []NullInt64, predicate Pred) ([]cellSpec, error) {
	type rawBound struct {
		lower *big.Int
		upper *big.Int
	}
	bounds := make(map[matrixKey]rawBound, len(header.JointBounds))
	for _, bound := range header.JointBounds {
		left, leftOK := leftIndex[bound.LeftValue]
		right, rightOK := rightIndex[bound.RightValue]
		if !leftOK || !rightOK {
			return nil, fmt.Errorf("joint bound (%v,%v) references a value absent from a dictionary", bound.LeftValue, bound.RightValue)
		}
		if bound.Max < bound.Min {
			return nil, &Infeasibility{
				Kind:   kindEmptyIntersection,
				Reason: fmt.Sprintf("joint bound at (%v,%v) has min greater than max", bound.LeftValue, bound.RightValue),
			}
		}
		key := matrixKey{left: left, right: right}
		candidateLower := new(big.Int).SetUint64(bound.Min)
		candidateUpper := new(big.Int).SetUint64(bound.Max)
		if candidateUpper.Cmp(rows) > 0 {
			candidateUpper.Set(rows)
		}
		if existing, exists := bounds[key]; exists {
			if candidateLower.Cmp(existing.lower) > 0 {
				existing.lower = new(big.Int).Set(candidateLower)
			}
			if candidateUpper.Cmp(existing.upper) < 0 {
				existing.upper = new(big.Int).Set(candidateUpper)
			}
			bounds[key] = existing
		} else {
			bounds[key] = rawBound{lower: candidateLower, upper: candidateUpper}
		}
	}

	cells := make([]cellSpec, 0, len(leftValues)*len(rightValues))
	for left, leftValue := range leftValues {
		for right, rightValue := range rightValues {
			key := matrixKey{left: left, right: right}
			bound, exists := bounds[key]
			if !exists {
				bound = rawBound{lower: new(big.Int), upper: new(big.Int).Set(rows)}
			}
			if bound.lower.Cmp(bound.upper) > 0 {
				return nil, &Infeasibility{
					Kind:   kindEmptyIntersection,
					Reason: fmt.Sprintf("intersected joint bound at (%v,%v) is empty", leftValue, rightValue),
				}
			}
			cells = append(cells, cellSpec{
				left:   left,
				right:  right,
				lower:  bound.lower,
				upper:  bound.upper,
				isTrue: evaluatesTrue(predicate, leftValue, rightValue),
			})
		}
	}
	return cells, nil
}

func lowerTotals(cells []cellSpec, leftFrequencies, rightFrequencies []uint64) ([]*big.Int, []*big.Int, []*big.Int, []*big.Int, *big.Int, *big.Int) {
	leftCount, rightCount := len(leftFrequencies), len(rightFrequencies)
	leftLowerSums := bigZeroSlice(leftCount)
	rightLowerSums := bigZeroSlice(rightCount)
	residualLeft := bigZeroSlice(leftCount)
	residualRight := bigZeroSlice(rightCount)
	residualTotal := new(big.Int)
	lowerTrue := new(big.Int)
	for _, cell := range cells {
		leftLowerSums[cell.left].Add(leftLowerSums[cell.left], cell.lower)
		rightLowerSums[cell.right].Add(rightLowerSums[cell.right], cell.lower)
		if cell.isTrue {
			lowerTrue.Add(lowerTrue, cell.lower)
		}
	}
	for index := range leftFrequencies {
		margin := new(big.Int).SetUint64(leftFrequencies[index])
		residualLeft[index].Sub(margin, leftLowerSums[index])
		residualTotal.Add(residualTotal, residualLeft[index])
	}
	for index := range rightFrequencies {
		margin := new(big.Int).SetUint64(rightFrequencies[index])
		residualRight[index].Sub(margin, rightLowerSums[index])
	}
	return leftLowerSums, rightLowerSums, residualLeft, residualRight, residualTotal, lowerTrue
}

func checkLowerMargins(leftLowerSums, rightLowerSums []*big.Int, leftFrequencies, rightFrequencies []uint64) error {
	for index, sum := range leftLowerSums {
		margin := new(big.Int).SetUint64(leftFrequencies[index])
		if sum.Cmp(margin) > 0 {
			return &Infeasibility{
				Kind:   kindLowerExceedsMargin,
				Reason: fmt.Sprintf("left dictionary item %d has joint lower bounds totaling %s above frequency %d", index, sum.String(), leftFrequencies[index]),
			}
		}
	}
	for index, sum := range rightLowerSums {
		margin := new(big.Int).SetUint64(rightFrequencies[index])
		if sum.Cmp(margin) > 0 {
			return &Infeasibility{
				Kind:   kindLowerExceedsMargin,
				Reason: fmt.Sprintf("right dictionary item %d has joint lower bounds totaling %s above frequency %d", index, sum.String(), rightFrequencies[index]),
			}
		}
	}
	return nil
}

func reachableFromUnsaturatedSourceEdges(network *flowNetwork, source, leftStart, rightStart int) []bool {
	seen := make([]bool, network.nodes)
	queue := make([]int, 0)
	for _, candidate := range network.edges[source] {
		if candidate.cap.Sign() > 0 {
			seen[candidate.to] = true
			queue = append(queue, candidate.to)
		}
	}
	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		for _, candidate := range network.edges[current] {
			if candidate.to == source || candidate.cap.Sign() == 0 || seen[candidate.to] {
				continue
			}
			if current >= leftStart && current < rightStart && candidate.to < leftStart {
				continue
			}
			if current >= rightStart && candidate.to >= leftStart && candidate.to < rightStart {
				continue
			}
			seen[candidate.to] = true
			queue = append(queue, candidate.to)
		}
	}
	return seen
}

func buildCutProof(reachable []bool, leftStart, rightStart int, residualLeft, residualRight []*big.Int, cells []cellSpec, total *big.Int) *CutProof {
	proof := &CutProof{
		ResidualTotal: new(big.Int).Set(total),
		CutCapacity:   new(big.Int),
		Required:      new(big.Int).Set(total),
	}
	for left := range residualLeft {
		if reachable[leftStart+left] {
			proof.SourceSideLeft = append(proof.SourceSideLeft, left)
		}
	}
	for right := range residualRight {
		if reachable[rightStart+right] {
			proof.SourceSideRight = append(proof.SourceSideRight, right)
		}
	}

	leftInSource := make(map[int]bool)
	for _, left := range proof.SourceSideLeft {
		leftInSource[left] = true
		proof.CutCapacity.Add(proof.CutCapacity, residualLeft[left])
	}
	rightInSource := make(map[int]bool)
	for _, right := range proof.SourceSideRight {
		rightInSource[right] = true
	}
	for _, cell := range cells {
		if leftInSource[cell.left] && !rightInSource[cell.right] {
			residualUpper := new(big.Int).Sub(cell.upper, cell.lower)
			proof.CutCapacity.Add(proof.CutCapacity, residualUpper)
		}
	}
	sort.Ints(proof.SourceSideLeft)
	sort.Ints(proof.SourceSideRight)
	return proof
}

func boolCost(isTrue, maximize bool) int64 {
	if maximize {
		if isTrue {
			return 0
		}
		return 1
	}
	if isTrue {
		return 1
	}
	return 0
}

func sparseTable(cells []cellSpec, flows []*big.Int, leftValues, rightValues []NullInt64) []SparseJointCount {
	table := make([]SparseJointCount, 0, len(cells))
	for index, cell := range cells {
		count := new(big.Int).Add(cell.lower, flows[index])
		if count.Sign() == 0 {
			continue
		}
		table = append(table, SparseJointCount{
			LeftValue:  leftValues[cell.left],
			RightValue: rightValues[cell.right],
			Count:      count.Uint64(),
		})
	}
	return table
}

func bigZeroSlice(count int) []*big.Int {
	result := make([]*big.Int, count)
	for index := range result {
		result[index] = new(big.Int)
	}
	return result
}
