package rca

import "sort"

// SCC is a strongly connected component of the anomaly subgraph.
type SCC struct {
	// ID is the stable, deterministic component index assigned by sorting
	// components by their lexicographically smallest member ID.
	ID int
	// Members are the node IDs in the component, sorted lexicographically.
	Members []string
	// Cyclic reports whether the component contains a directed cycle:
	// more than one member, or a self-loop on a singleton.
	Cyclic bool
}

// tarjanSCC runs Tarjan's algorithm on the given directed adjacency.
//
// nodes must be sorted lexicographically and adjacency targets are expected
// to be sorted; iteration order is therefore fully deterministic. The
// returned components are re-indexed by their smallest member ID so output
// does not depend on Tarjan's DFS discovery order.
func tarjanSCC(nodes []string, adj map[string][]string, selfLoop map[string]bool) []SCC {
	indexOf := make(map[string]int, len(nodes))
	for i, id := range nodes {
		indexOf[id] = i
	}

	indices := make([]int, len(nodes))
	low := make([]int, len(nodes))
	onStack := make([]bool, len(nodes))
	for i := range indices {
		indices[i] = -1
		low[i] = -1
	}

	stack := make([]string, 0, len(nodes))
	components := make([][]string, 0)
	nextIndex := 0

	var strongConnect func(v string)
	strongConnect = func(v string) {
		vi := indexOf[v]
		indices[vi] = nextIndex
		low[vi] = nextIndex
		nextIndex++
		stack = append(stack, v)
		onStack[vi] = true

		for _, w := range adj[v] {
			wi, ok := indexOf[w]
			if !ok {
				continue
			}
			if indices[wi] == -1 {
				strongConnect(w)
				if low[wi] < low[vi] {
					low[vi] = low[wi]
				}
			} else if onStack[wi] {
				if indices[wi] < low[vi] {
					low[vi] = indices[wi]
				}
			}
		}

		if low[vi] == indices[vi] {
			comp := make([]string, 0)
			for {
				w := stack[len(stack)-1]
				stack = stack[:len(stack)-1]
				onStack[indexOf[w]] = false
				comp = append(comp, w)
				if w == v {
					break
				}
			}
			sort.Strings(comp)
			components = append(components, comp)
		}
	}

	for _, id := range nodes {
		if indices[indexOf[id]] == -1 {
			strongConnect(id)
		}
	}

	// Stable ordering: by lexicographically smallest member.
	sort.Slice(components, func(i, j int) bool {
		return components[i][0] < components[j][0]
	})

	sccs := make([]SCC, 0, len(components))
	for id, members := range components {
		cyclic := len(members) > 1
		if !cyclic && selfLoop[members[0]] {
			cyclic = true
		}
		sccs = append(sccs, SCC{ID: id, Members: members, Cyclic: cyclic})
	}
	return sccs
}

// condensationEdge is a deduplicated weighted edge between two SCCs.
type condensationEdge struct {
	From      int
	To        int
	Weight    float64
	EdgeCount int
}

// buildCondensation collapses SCCs into a DAG. Parallel inter-component
// edges are summed into a single weighted edge. The result is acyclic by
// construction (every edge connects distinct SCCs of the condensation).
func buildCondensation(sccOf map[string]int, sccCount int, edges []causalEdge) []condensationEdge {
	type pair struct{ from, to int }
	agg := make(map[pair]*condensationEdge)
	for _, e := range edges {
		from, ok1 := sccOf[e.Caller]
		to, ok2 := sccOf[e.Callee]
		if !ok1 || !ok2 || from == to {
			continue
		}
		key := pair{from, to}
		ce := agg[key]
		if ce == nil {
			ce = &condensationEdge{From: from, To: to}
			agg[key] = ce
		}
		ce.Weight += e.Weight
		ce.EdgeCount++
	}
	out := make([]condensationEdge, 0, len(agg))
	for _, ce := range agg {
		out = append(out, *ce)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].From != out[j].From {
			return out[i].From < out[j].From
		}
		return out[i].To < out[j].To
	})
	return out
}
