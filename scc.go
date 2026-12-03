package wfg

import "sort"

// SCC is a strongly connected component of the WFG. Cyclic is true when the
// component contains a directed cycle: any SCC with more than one node, or a
// single node with a self-wait edge.
type SCC struct {
	Nodes  []TxnID
	Cyclic bool
}

// TarjanSCC runs Tarjan's algorithm in O(V+E) and returns the SCCs ordered by
// their lexicographically smallest member; nodes inside each SCC are sorted.
// Adjacency lists are pre-sorted, so traversal and output are deterministic.
func (g *Graph) TarjanSCC() []SCC {
	index := make(map[TxnID]int, len(g.Nodes))
	low := make(map[TxnID]int, len(g.Nodes))
	onStack := make(map[TxnID]bool, len(g.Nodes))
	stack := make([]TxnID, 0, len(g.Nodes))
	sccs := make([]SCC, 0)
	next := 0

	var visit func(v TxnID)
	visit = func(v TxnID) {
		index[v] = next
		low[v] = next
		next++
		stack = append(stack, v)
		onStack[v] = true

		for _, w := range g.adj[v] {
			if _, known := index[w]; !known {
				visit(w)
				if low[w] < low[v] {
					low[v] = low[w]
				}
			} else if onStack[w] && index[w] < low[v] {
				low[v] = index[w]
			}
		}

		if low[v] != index[v] {
			return
		}
		component := make([]TxnID, 0)
		for {
			top := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			onStack[top] = false
			component = append(component, top)
			if top == v {
				break
			}
		}
		sort.Slice(component, func(i, j int) bool { return component[i] < component[j] })
		cyclic := len(component) > 1
		if len(component) == 1 {
			single := component[0]
			for _, w := range g.adj[single] {
				if w == single {
					cyclic = true
					break
				}
			}
		}
		sccs = append(sccs, SCC{Nodes: component, Cyclic: cyclic})
	}

	for _, node := range g.Nodes {
		if _, known := index[node]; !known {
			visit(node)
		}
	}

	sort.Slice(sccs, func(i, j int) bool { return sccs[i].Nodes[0] < sccs[j].Nodes[0] })
	return sccs
}
