package optimizer

import (
	"math/bits"
	"math/rand"
	"testing"
)

// naivePairs enumerates all unordered connected-adjacent pairs by brute
// force: every non-empty proper subset S1 that is connected, every
// non-empty connected S2 disjoint from S1 with an edge between, each
// unordered pair reported once (canonicalized as (min, max)).
func naivePairs(n int, adj []uint64) map[[2]uint64]bool {
	full := uint64(1)<<n - 1
	connected := func(s uint64) bool {
		// BFS from the lowest set bit.
		reach := s & -s
		for {
			grow := reach
			for v := reach; v != 0; v &= v - 1 {
				grow |= adj[bits.TrailingZeros64(v)]
			}
			grow &= s
			if grow == reach {
				return reach == s
			}
			reach = grow
		}
	}
	adjacent := func(a, b uint64) bool {
		for v := a; v != 0; v &= v - 1 {
			if adj[bits.TrailingZeros64(v)]&b != 0 {
				return true
			}
		}
		return false
	}
	out := map[[2]uint64]bool{}
	for s1 := uint64(1); s1 < full; s1++ {
		if !connected(s1) {
			continue
		}
		rest := full &^ s1
		for s2 := rest; s2 != 0; s2 = (s2 - 1) & rest {
			if !connected(s2) || !adjacent(s1, s2) {
				continue
			}
			a, b := s1, s2
			if a > b {
				a, b = b, a
			}
			out[[2]uint64{a, b}] = true
		}
	}
	return out
}

// TestDPccpPairs verifies that the DPccp enumerator produces exactly the
// set of connected-complement pairs on random graphs (paths, stars,
// cycles, dense random graphs).
func TestDPccpPairs(t *testing.T) {
	rnd := rand.New(rand.NewSource(7))
	for iter := 0; iter < 200; iter++ {
		n := 2 + rnd.Intn(7) // 2..8 vertices
		adj := make([]uint64, n)
		addEdge := func(u, v int) {
			adj[u] |= uint64(1) << v
			adj[v] |= uint64(1) << u
		}
		// Random spanning tree keeps the graph connected.
		for v := 1; v < n; v++ {
			addEdge(v, rnd.Intn(v))
		}
		// Extra random edges create cycles.
		for i := 0; i < n; i++ {
			u, v := rnd.Intn(n), rnd.Intn(n)
			if u != v {
				addEdge(u, v)
			}
		}
		got := map[[2]uint64]bool{}
		for _, p := range enumeratePairs(n, adj) {
			a, b := p[0], p[1]
			if a == b || a&b != 0 {
				t.Fatalf("iter %d: invalid pair (%b, %b)", iter, a, b)
			}
			if a > b {
				a, b = b, a
			}
			if got[[2]uint64{a, b}] {
				t.Fatalf("iter %d: duplicate pair (%b, %b)", iter, a, b)
			}
			got[[2]uint64{a, b}] = true
		}
		want := naivePairs(n, adj)
		if len(got) != len(want) {
			t.Fatalf("iter %d: DPccp emitted %d pairs, want %d", iter, len(got), len(want))
		}
		for p := range want {
			if !got[p] {
				t.Fatalf("iter %d: missing pair (%b, %b)", iter, p[0], p[1])
			}
		}
	}
}
