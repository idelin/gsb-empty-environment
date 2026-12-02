package indexsplit

import (
	"math/bits"
)

// Solution is an optimal correctness-preserving partial order.
type Solution struct {
	Order     Order
	EdgeCount int
}

// SolveMinimalOrder finds the minimum number of forward batch-order edges
// whose every topological extension is equivalent to the original batch on all
// candidate initial tables.
//
// The search is exact for n <= 10. It uses counterexample-guided branching:
// for a candidate edge set, one bad topological extension must be excluded by
// at least one edge inverted by that extension. Iterative deepening proves
// optimality.
func SolveMinimalOrder(reference *ReferenceSet) (*Solution, error) {
	n := len(reference.Batch.Transactions)
	if n == 0 {
		return &Solution{Order: Order{}, EdgeCount: 0}, nil
	}

	for limit := 0; limit <= n-1; limit++ {
		failed := make(map[uint64]bool)
		var search func(mask uint64, depth int) (uint64, bool)
		search = func(mask uint64, depth int) (uint64, bool) {
			if failed[mask] {
				return 0, false
			}
			current := maskToOrder(n, mask)
			badExtension, hasBad, _ := findBadExtensionParallel(reference, current)
			if !hasBad {
				return mask, true
			}
			if depth == limit {
				failed[mask] = true
				return 0, false
			}

			candidates := InvertedPairBits(n, badExtension)
			for _, bit := range candidates {
				edgeBit := uint64(1) << bit
				if mask&edgeBit != 0 {
					continue
				}
				nextMask := mask | edgeBit
				if failed[nextMask] {
					continue
				}
				if result, ok := search(nextMask, depth+1); ok {
					return result, true
				}
			}
			failed[mask] = true
			return 0, false
		}

		if mask, ok := search(0, 0); ok {
			order := maskToOrder(n, mask)
			return &Solution{Order: order, EdgeCount: len(order.Edges)}, nil
		}
	}

	// The complete adjacent chain is always equivalent because its only
	// topological extension is the original order.
	fallback := uint64(0)
	for i := 0; i+1 < n; i++ {
		fallback |= uint64(1) << pairBit(n, Edge{From: i, To: i + 1})
	}
	order := maskToOrder(n, fallback)
	return &Solution{Order: order, EdgeCount: len(order.Edges)}, nil
}

// SolveChainOrder finds the minimum subset of the original adjacent sequence
// edges (i -> i+1). This is the strict "only delete cross-transaction chain
// edges" interpretation. It exhaustively checks all 2^(n-1) subsets in
// increasing retained-edge count.
func SolveChainOrder(reference *ReferenceSet) (*Solution, error) {
	n := len(reference.Batch.Transactions)
	if n == 0 {
		return &Solution{Order: Order{}, EdgeCount: 0}, nil
	}
	adjacentCount := n - 1

	for edgeCount := 0; edgeCount <= adjacentCount; edgeCount++ {
		for subset := 0; subset < 1<<adjacentCount; subset++ {
			if bits.OnesCount(uint(subset)) != edgeCount {
				continue
			}
			var edges []Edge
			for i := 0; i < adjacentCount; i++ {
				if subset&(1<<i) != 0 {
					edges = append(edges, Edge{From: i, To: i + 1})
				}
			}
			order := Order{Edges: edges}
			if _, hasBad, _ := findBadExtensionParallel(reference, order); !hasBad {
				return &Solution{Order: order, EdgeCount: edgeCount}, nil
			}
		}
	}

	edges := make([]Edge, 0, adjacentCount)
	for i := 0; i < adjacentCount; i++ {
		edges = append(edges, Edge{From: i, To: i + 1})
	}
	return &Solution{Order: Order{Edges: edges}, EdgeCount: adjacentCount}, nil
}
