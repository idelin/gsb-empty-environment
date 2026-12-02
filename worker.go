package indexsplit

import (
	"fmt"
	"math/bits"
)

// WorkerPlan is a concrete two-maintainer split. Each worker processes its
// assigned transactions in original batch order. Local consecutive edges are
// implicit queue order; CrossEdges are the explicit synchronization edges
// between workers.
type WorkerPlan struct {
	Assignment     []int
	Workers        [2][]int
	LocalEdges     []Edge
	CrossEdges     []Edge
	Order          Order
	CrossEdgeCount int
	TotalEdgeCount int
	ExtensionCount int
}

func assignmentFromMask(n int, mask uint64) []int {
	assignment := make([]int, n)
	for i := 0; i < n; i++ {
		if mask&(uint64(1)<<i) != 0 {
			assignment[i] = 1
		}
	}
	return assignment
}

func assignmentMask(assignment []int) uint64 {
	var mask uint64
	for i, worker := range assignment {
		if worker == 1 {
			mask |= uint64(1) << i
		}
	}
	return mask
}

// BuildWorkerPlan constructs the full precedence graph for an assignment and
// explicit cross-worker edges.
func BuildWorkerPlan(n int, assignment []int, crossEdges []Edge) (*WorkerPlan, error) {
	if len(assignment) != n {
		return nil, fmt.Errorf("assignment length %d does not match transaction count %d", len(assignment), n)
	}
	workers := [2][]int{{}, {}}
	for txIndex, worker := range assignment {
		if worker != 0 && worker != 1 {
			return nil, fmt.Errorf("worker assignment %d at transaction %d is not 0 or 1", worker, txIndex)
		}
		workers[worker] = append(workers[worker], txIndex)
	}

	plan := &WorkerPlan{Assignment: append([]int(nil), assignment...), Workers: workers}
	for _, list := range workers {
		for i := 1; i < len(list); i++ {
			plan.LocalEdges = append(plan.LocalEdges, Edge{From: list[i-1], To: list[i]})
		}
	}

	crossSet := make(map[Edge]bool)
	for _, edge := range crossEdges {
		if edge.From < 0 || edge.From >= n || edge.To < 0 || edge.To >= n {
			return nil, fmt.Errorf("cross edge %s out of range", edge)
		}
		if assignment[edge.From] == assignment[edge.To] {
			return nil, fmt.Errorf("edge %s is not cross-worker for assignment %v", edge, assignment)
		}
		if edge.From >= edge.To {
			return nil, fmt.Errorf("cross edge %s must follow original batch order", edge)
		}
		if crossSet[edge] {
			continue
		}
		crossSet[edge] = true
		plan.CrossEdges = append(plan.CrossEdges, edge)
	}

	allEdges := make([]Edge, 0, len(plan.LocalEdges)+len(plan.CrossEdges))
	allEdges = append(allEdges, plan.LocalEdges...)
	allEdges = append(allEdges, plan.CrossEdges...)
	order, err := NormalizeOrder(n, allEdges)
	if err != nil {
		return nil, err
	}
	plan.Order = order
	plan.CrossEdgeCount = len(plan.CrossEdges)
	plan.TotalEdgeCount = len(order.Edges)
	return plan, nil
}

// SolveWorkerCrossEdges finds the minimum number of explicit cross-worker
// edges for one fixed assignment.
func SolveWorkerCrossEdges(reference *ReferenceSet, assignment []int) (*WorkerPlan, error) {
	n := len(reference.Batch.Transactions)
	if len(assignment) != n {
		return nil, fmt.Errorf("assignment length %d does not match %d", len(assignment), n)
	}
	cache := newOrderGoodCache()

	var fixedMask uint64
	allowed := make(map[int]bool)
	workers := [2][]int{{}, {}}
	for txIndex, worker := range assignment {
		if worker != 0 && worker != 1 {
			return nil, fmt.Errorf("invalid worker %d", worker)
		}
		workers[worker] = append(workers[worker], txIndex)
	}
	for _, list := range workers {
		for i := 1; i < len(list); i++ {
			fixedMask |= uint64(1) << pairBit(n, Edge{From: list[i-1], To: list[i]})
		}
	}
	for _, edge := range AllForwardEdges(n) {
		if assignment[edge.From] != assignment[edge.To] {
			allowed[pairBit(n, edge)] = true
		}
	}

	maxCross := len(allowed)
	for limit := 0; limit <= maxCross; limit++ {
		failed := make(map[uint64]bool)
		var search func(selected uint64, depth int) (uint64, bool)
		search = func(selected uint64, depth int) (uint64, bool) {
			if failed[selected] {
				return 0, false
			}
			fullMask := fixedMask | selected
			order := maskToOrder(n, fullMask)
			bad, hasBad, _ := findBadExtension(reference, order, cache)
			if !hasBad {
				return selected, true
			}
			if depth == limit {
				failed[selected] = true
				return 0, false
			}
			for _, bit := range InvertedPairBits(n, bad) {
				edgeBit := uint64(1) << bit
				if !allowed[bit] || selected&edgeBit != 0 || fixedMask&edgeBit != 0 {
					continue
				}
				if result, ok := search(selected|edgeBit, depth+1); ok {
					return result, true
				}
			}
			failed[selected] = true
			return 0, false
		}
		if selected, ok := search(0, 0); ok {
			var cross []Edge
			for bit := 0; bit < n*(n-1)/2; bit++ {
				if selected&(uint64(1)<<bit) != 0 {
					cross = append(cross, edgeAtBit(n, bit))
				}
			}
			plan, err := BuildWorkerPlan(n, assignment, cross)
			if err != nil {
				return nil, err
			}
			plan.ExtensionCount = len(plan.Order.Extensions(n))
			return plan, nil
		}
	}
	return nil, fmt.Errorf("no worker cross-edge solution for assignment %v", assignment)
}

// SolveTwoWorker enumerates both worker assignments and cross-edge sets.
//
// Because the assignment is part of the split decision, a contiguous assignment
// with the single boundary edge always reconstructs the original chain. Thus
// the global minimum is either zero cross edges (two independently safe worker
// queues) or one cross edge. The search still exhaustively checks every
// zero-cross assignment and every one-cross candidate, choosing a plan with
// the largest number of permitted topological extensions among optimal plans.
func SolveTwoWorker(reference *ReferenceSet) (*WorkerPlan, error) {
	n := len(reference.Batch.Transactions)
	if n == 0 {
		return &WorkerPlan{Assignment: []int{}, Workers: [2][]int{{}, {}}, Order: Order{}}, nil
	}
	cache := newOrderGoodCache()
	allMasks := uint64(1) << n

	var bestZero *WorkerPlan
	bestZeroExtensions := -1
	bestZeroBalance := n + 1
	for mask := uint64(0); mask < allMasks; mask++ {
		assignment := assignmentFromMask(n, mask)
		if n >= 2 && (bits.OnesCount64(mask) == 0 || bits.OnesCount64(mask) == n) {
			continue
		}
		plan, err := BuildWorkerPlan(n, assignment, nil)
		if err != nil {
			return nil, err
		}
		_, hasBad, checked := findBadExtension(reference, plan.Order, cache)
		if hasBad {
			continue
		}
		balance := absInt(len(plan.Workers[0]) - len(plan.Workers[1]))
		if checked > bestZeroExtensions || (checked == bestZeroExtensions && balance < bestZeroBalance) ||
			(checked == bestZeroExtensions && balance == bestZeroBalance && mask < assignmentMask(bestZeroAssignment(bestZero))) {
			bestZero = plan
			bestZero.ExtensionCount = checked
			bestZeroExtensions = checked
			bestZeroBalance = balance
		}
	}
	if bestZero != nil {
		return bestZero, nil
	}

	var bestOne *WorkerPlan
	bestOneExtensions := -1
	var bestOneMask uint64 = ^uint64(0)
	for mask := uint64(0); mask < allMasks; mask++ {
		assignment := assignmentFromMask(n, mask)
		if n >= 2 && (bits.OnesCount64(mask) == 0 || bits.OnesCount64(mask) == n) {
			continue
		}
		for _, edge := range AllForwardEdges(n) {
			if assignment[edge.From] == assignment[edge.To] {
				continue
			}
			plan, err := BuildWorkerPlan(n, assignment, []Edge{edge})
			if err != nil {
				return nil, err
			}
			_, hasBad, checked := findBadExtension(reference, plan.Order, cache)
			if hasBad {
				continue
			}
			if checked > bestOneExtensions || (checked == bestOneExtensions && mask < bestOneMask) {
				bestOne = plan
				bestOne.ExtensionCount = checked
				bestOneExtensions = checked
				bestOneMask = mask
			}
		}
	}
	if bestOne == nil {
		return nil, fmt.Errorf("internal error: contiguous boundary split should always be valid")
	}
	return bestOne, nil
}

func bestZeroAssignment(plan *WorkerPlan) []int {
	if plan == nil {
		return nil
	}
	return plan.Assignment
}

func absInt(v int) int {
	if v < 0 {
		return -v
	}
	return v
}

// AssignTwoWorkers colors an existing partial order's nodes to minimize the
// number of direct edges crossing the two workers. Both workers are non-empty
// when n >= 2. Ties prefer a balanced assignment.
func AssignTwoWorkers(n int, order Order) ([]int, []Edge) {
	bestAssignment := make([]int, n)
	bestCrossing := []Edge{}
	bestCount := n + 1
	bestBalance := n + 1
	for mask := uint64(0); mask < uint64(1)<<n; mask++ {
		if n >= 2 && (bits.OnesCount64(mask) == 0 || bits.OnesCount64(mask) == n) {
			continue
		}
		assignment := assignmentFromMask(n, mask)
		var crossing []Edge
		for _, edge := range order.Edges {
			if assignment[edge.From] != assignment[edge.To] {
				crossing = append(crossing, edge)
			}
		}
		balance := absInt(bits.OnesCount64(mask) - (n - int(bits.OnesCount64(mask))))
		if len(crossing) < bestCount || (len(crossing) == bestCount && balance < bestBalance) ||
			(len(crossing) == bestCount && balance == bestBalance && mask < assignmentMask(bestAssignment)) {
			bestAssignment = assignment
			bestCrossing = crossing
			bestCount = len(crossing)
			bestBalance = balance
		}
	}
	return bestAssignment, bestCrossing
}
