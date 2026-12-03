package wfg

import "sort"

// Cycle is an elementary (simple) directed cycle. Nodes[0] is the
// lexicographically smallest vertex of the cycle and the closing edge
// Nodes[len(Nodes)-1] -> Nodes[0] is implicit.
type Cycle struct {
	Nodes []TxnID
}

// Len returns the number of vertices (and edges) in the cycle.
func (c Cycle) Len() int {
	return len(c.Nodes)
}

// Contains reports whether the cycle contains id.
func (c Cycle) Contains(id TxnID) bool {
	for _, node := range c.Nodes {
		if node == id {
			return true
		}
	}
	return false
}

// EnumerateCycles enumerates every elementary directed cycle exactly once using
// canonical-start DFS (Tiernan-style): a cycle is only expanded through
// vertices whose sorted index is at least the root's index, and it is emitted
// when an edge closes back to the root. Each simple directed cycle therefore
// has a unique canonical root (its smallest node) and traversal direction.
//
// Cycles are returned in deterministic lexicographic order. The algorithm is
// exact; its output is inherently exponential in the number of elementary
// cycles, which is bounded by the small deadlock subgraphs coordinators see.
func (g *Graph) EnumerateCycles() []Cycle {
	cycles := make([]Cycle, 0)
	path := make([]TxnID, 0, 8)
	onPath := make(map[TxnID]bool)

	var dfs func(startIndex int, v TxnID)
	dfs = func(startIndex int, v TxnID) {
		path = append(path, v)
		onPath[v] = true
		root := g.Nodes[startIndex]

		for _, w := range g.adj[v] {
			nextIndex := g.index[w]
			if nextIndex < startIndex {
				continue
			}
			if w == root {
				cycles = append(cycles, Cycle{Nodes: append([]TxnID(nil), path...)})
				continue
			}
			if onPath[w] {
				continue
			}
			dfs(startIndex, w)
		}

		path = path[:len(path)-1]
		delete(onPath, v)
	}

	for start := range g.Nodes {
		dfs(start, g.Nodes[start])
	}

	sort.Slice(cycles, func(i, j int) bool {
		return compareTxnSlices(cycles[i].Nodes, cycles[j].Nodes) < 0
	})
	return cycles
}

func compareTxnSlices(a, b []TxnID) int {
	common := len(a)
	if len(b) < common {
		common = len(b)
	}
	for i := 0; i < common; i++ {
		if a[i] != b[i] {
			if a[i] < b[i] {
				return -1
			}
			return 1
		}
	}
	switch {
	case len(a) < len(b):
		return -1
	case len(a) > len(b):
		return 1
	default:
		return 0
	}
}
