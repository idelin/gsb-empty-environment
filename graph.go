package wfg

import "sort"

// directedPair identifies a directed wait relationship waiter -> holder.
type directedPair struct {
	from TxnID
	to   TxnID
}

// Graph is the immutable deterministic directed wait-for graph built from a
// Snapshot. Parallel reports on the same directed pair (different keys/gens)
// are retained as edge evidence while adjacency is deduplicated and sorted.
type Graph struct {
	Nodes []TxnID
	index map[TxnID]int
	adj   map[TxnID][]TxnID
	links map[directedPair][]Edge
}

// BuildGraph constructs a Graph from a collector snapshot. Node and neighbor
// orders are sorted so every algorithm run is deterministic.
func BuildGraph(snap Snapshot) *Graph {
	g := &Graph{
		index: make(map[TxnID]int),
		adj:   make(map[TxnID][]TxnID),
		links: make(map[directedPair][]Edge),
	}
	seen := make(map[TxnID]struct{})
	neighborSeen := make(map[directedPair]struct{})

	for _, e := range snap.Edges {
		seen[e.Waiter] = struct{}{}
		seen[e.Holder] = struct{}{}
		p := directedPair{from: e.Waiter, to: e.Holder}
		g.links[p] = append(g.links[p], e)
		if _, dup := neighborSeen[p]; !dup {
			neighborSeen[p] = struct{}{}
			g.adj[e.Waiter] = append(g.adj[e.Waiter], e.Holder)
		}
	}

	g.Nodes = make([]TxnID, 0, len(seen))
	for id := range seen {
		g.Nodes = append(g.Nodes, id)
	}
	sort.Slice(g.Nodes, func(i, j int) bool { return g.Nodes[i] < g.Nodes[j] })

	for i, id := range g.Nodes {
		g.index[id] = i
		sort.Slice(g.adj[id], func(i, j int) bool { return g.adj[id][i] < g.adj[id][j] })
	}
	return g
}

// Outgoing returns the sorted unique neighbors of v.
func (g *Graph) Outgoing(v TxnID) []TxnID {
	return g.adj[v]
}

// EdgesBetween returns all reported edges supporting the directed pair from -> to.
func (g *Graph) EdgesBetween(from, to TxnID) []Edge {
	return g.links[directedPair{from: from, to: to}]
}

// HasEdge reports whether the graph contains the directed edge from -> to.
func (g *Graph) HasEdge(from, to TxnID) bool {
	_, ok := g.links[directedPair{from: from, to: to}]
	return ok
}

// NodeIndex returns the deterministic sorted index of a node.
func (g *Graph) NodeIndex(v TxnID) (int, bool) {
	i, ok := g.index[v]
	return i, ok
}
