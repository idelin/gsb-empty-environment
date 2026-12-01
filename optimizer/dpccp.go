package optimizer

import "math/bits"

// pairEnumerator implements DPccp (Moerkotte & Neumann, "Analysis of Two
// Existing and One New Dynamic Programming Algorithm for the Generation of
// Optimal Bushy Join Trees without Cross Products"): it enumerates every
// unordered pair (S1, S2) of disjoint, connected, non-empty vertex sets
// that are adjacent in the query graph, exactly once.
//
// Vertices are table indexes 0..n-1; sets are bitmasks. Adjacency is the
// query-graph adjacency (two tables co-occur in some join's SES).
type pairEnumerator struct {
	n     int
	adj   []uint64
	pairs [][2]uint64
}

func bmask(i int) uint64 { return uint64(1)<<i - 1 } // vertices 0..i-1

// neighbors returns the vertices outside s adjacent to s.
func (e *pairEnumerator) neighbors(s uint64) uint64 {
	var n uint64
	for v := s; v != 0; v &= v - 1 {
		n |= e.adj[bits.TrailingZeros64(v)]
	}
	return n &^ s
}

// enumeratePairs returns all connected-complement pairs of the graph.
func enumeratePairs(n int, adj []uint64) [][2]uint64 {
	e := &pairEnumerator{n: n, adj: adj}
	full := uint64(1)<<n - 1
	for i := n - 1; i >= 0; i-- {
		s := uint64(1) << i
		e.emitCsg(s, full)
		e.enumerateCsgRec(s, bmask(i), full)
	}
	return e.pairs
}

func (e *pairEnumerator) enumerateCsgRec(s, x, full uint64) {
	n := e.neighbors(s) &^ x
	for sub := n; sub != 0; sub = (sub - 1) & n {
		e.emitCsg(s|sub, full)
	}
	for sub := n; sub != 0; sub = (sub - 1) & n {
		e.enumerateCsgRec(s|sub, x|n, full)
	}
}

// emitCsg is invoked for every connected subgraph s1; it enumerates the
// connected complements s2 in the neighborhood of s1.
//
// Each unordered pair is reported once, with min(s1) < min(s2): vertices
// below min(s1) are excluded from s2, and while growing s2 from a seed
// v_i, smaller seeds (neighbors of s1) are excluded so that the seed of
// each s2 is its smallest s1-adjacent vertex.
func (e *pairEnumerator) emitCsg(s1, full uint64) {
	if s1 == full {
		return
	}
	minv := bits.TrailingZeros64(s1)
	x := s1 | bmask(minv)
	n := e.neighbors(s1) &^ x
	for i := e.n - 1; i >= 0; i-- {
		if n&(uint64(1)<<i) != 0 {
			s2 := uint64(1) << i
			e.pairs = append(e.pairs, [2]uint64{s1, s2})
			e.enumerateCmpRec(s1, s2, x|(n&bmask(i)))
		}
	}
}

func (e *pairEnumerator) enumerateCmpRec(s1, s2, x uint64) {
	n := e.neighbors(s2) &^ x
	for sub := n; sub != 0; sub = (sub - 1) & n {
		e.pairs = append(e.pairs, [2]uint64{s1, s2 | sub})
	}
	for sub := n; sub != 0; sub = (sub - 1) & n {
		e.enumerateCmpRec(s1, s2|sub, x|n)
	}
}

// buildAdjacency derives the query-graph adjacency: two tables are adjacent
// iff some join operator references both in its SES.
func buildAdjacency(n int, ops []*joinOp) []uint64 {
	adj := make([]uint64, n)
	for _, op := range ops {
		ses := op.ses
		for u := ses; u != 0; u &= u - 1 {
			i := bits.TrailingZeros64(u)
			adj[i] |= ses &^ (uint64(1) << i)
		}
	}
	return adj
}
