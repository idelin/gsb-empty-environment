package indexsplit

import (
	"fmt"
	"sort"
)

// Edge is a directed transaction precedence constraint From -> To.
type Edge struct {
	From int
	To   int
}

func (e Edge) String() string { return fmt.Sprintf("%d->%d", e.From, e.To) }

// Order is a candidate partial order represented by its direct edges.
type Order struct {
	Edges []Edge
}

// NormalizeOrder validates and canonicalizes an order. Edges may point in any
// direction for a generic candidate checker; the optimizers only emit forward
// edges in original batch order.
func NormalizeOrder(n int, edges []Edge) (Order, error) {
	seen := make(map[Edge]bool, len(edges))
	normalized := make([]Edge, 0, len(edges))
	for _, edge := range edges {
		if edge.From < 0 || edge.From >= n || edge.To < 0 || edge.To >= n {
			return Order{}, fmt.Errorf("edge %s has transaction index outside [0,%d)", edge, n)
		}
		if edge.From == edge.To {
			return Order{}, fmt.Errorf("self edge %s", edge)
		}
		if seen[edge] {
			continue
		}
		seen[edge] = true
		normalized = append(normalized, edge)
	}
	sort.Slice(normalized, func(i, j int) bool {
		if normalized[i].From != normalized[j].From {
			return normalized[i].From < normalized[j].From
		}
		return normalized[i].To < normalized[j].To
	})
	order := Order{Edges: normalized}
	if !order.IsDAG(n) {
		return Order{}, fmt.Errorf("order contains a cycle")
	}
	return order, nil
}

// MustOrder panics on an invalid order and is intended for test fixtures.
func MustOrder(n int, edges ...Edge) Order {
	order, err := NormalizeOrder(n, edges)
	if err != nil {
		panic(err)
	}
	return order
}

func (o Order) PredMasks(n int) []uint64 {
	pred := make([]uint64, n)
	for _, edge := range o.Edges {
		pred[edge.To] |= 1 << edge.From
	}
	return pred
}

// IsDAG reports whether the edge graph is acyclic.
func (o Order) IsDAG(n int) bool {
	indegree := make([]int, n)
	adjacency := make([][]int, n)
	for _, edge := range o.Edges {
		adjacency[edge.From] = append(adjacency[edge.From], edge.To)
		indegree[edge.To]++
	}
	queue := make([]int, 0, n)
	for i := 0; i < n; i++ {
		if indegree[i] == 0 {
			queue = append(queue, i)
		}
	}
	visited := 0
	for head := 0; head < len(queue); head++ {
		node := queue[head]
		visited++
		for _, next := range adjacency[node] {
			indegree[next]--
			if indegree[next] == 0 {
				queue = append(queue, next)
			}
		}
	}
	return visited == n
}

// ForEachExtension enumerates every topological order in ascending available
// transaction-ID order. The callback may return true to stop early.
func ForEachExtension(n int, edges []Edge, fn func(order []int) bool) int {
	pred := make([]uint64, n)
	for _, edge := range edges {
		pred[edge.To] |= 1 << edge.From
	}
	allMask := uint64(1)<<n - 1
	count := 0
	var dfs func(remaining, done uint64, path []int) bool
	dfs = func(remaining, done uint64, path []int) bool {
		if remaining == 0 {
			count++
			return fn(path)
		}
		for next := 0; next < n; next++ {
			bit := uint64(1) << next
			if remaining&bit == 0 {
				continue
			}
			if pred[next]&^done != 0 {
				continue
			}
			path = append(path, next)
			if dfs(remaining&^bit, done|bit, path) {
				return true
			}
			path = path[:len(path)-1]
		}
		return false
	}
	dfs(allMask, 0, make([]int, 0, n))
	return count
}

// Extensions returns all topological orders. It is convenient for tests and
// small components; production verification uses ForEachExtension.
func (o Order) Extensions(n int) [][]int {
	var extensions [][]int
	ForEachExtension(n, o.Edges, func(order []int) bool {
		extensions = append(extensions, append([]int(nil), order...))
		return false
	})
	return extensions
}

// AllForwardEdges returns every original-batch precedence pair i<j.
func AllForwardEdges(n int) []Edge {
	edges := make([]Edge, 0, n*(n-1)/2)
	for from := 0; from < n; from++ {
		for to := from + 1; to < n; to++ {
			edges = append(edges, Edge{From: from, To: to})
		}
	}
	return edges
}

func pairBit(n int, edge Edge) int {
	bit := 0
	for from := 0; from < n; from++ {
		for to := from + 1; to < n; to++ {
			if from == edge.From && to == edge.To {
				return bit
			}
			bit++
		}
	}
	return -1
}

func edgeAtBit(n, bit int) Edge {
	current := 0
	for from := 0; from < n; from++ {
		for to := from + 1; to < n; to++ {
			if current == bit {
				return Edge{From: from, To: to}
			}
			current++
		}
	}
	return Edge{}
}

func maskToOrder(n int, mask uint64) Order {
	var edges []Edge
	pairCount := n * (n - 1) / 2
	for bit := 0; bit < pairCount; bit++ {
		if mask&(uint64(1)<<bit) != 0 {
			edges = append(edges, edgeAtBit(n, bit))
		}
	}
	return Order{Edges: edges}
}

func orderToMask(n int, order Order) (uint64, error) {
	var mask uint64
	for _, edge := range order.Edges {
		if edge.From >= edge.To {
			return 0, fmt.Errorf("mask optimizer only accepts forward edges, got %s", edge)
		}
		bit := pairBit(n, edge)
		if bit < 0 {
			return 0, fmt.Errorf("unknown edge %s", edge)
		}
		mask |= uint64(1) << bit
	}
	return mask, nil
}

func orderKey(order []int) string {
	key := make([]byte, len(order))
	for i, txIndex := range order {
		key[i] = byte(txIndex)
	}
	return string(key)
}

// InvertedPairBits returns all forward original pairs whose relative order in
// permutation is reversed. One of these edges excludes the permutation.
func InvertedPairBits(n int, permutation []int) []int {
	position := make([]int, n)
	for pos, txIndex := range permutation {
		position[txIndex] = pos
	}
	var bits []int
	for from := 0; from < n; from++ {
		for to := from + 1; to < n; to++ {
			if position[to] < position[from] {
				bits = append(bits, pairBit(n, Edge{From: from, To: to}))
			}
		}
	}
	return bits
}
