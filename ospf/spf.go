package ospf

import (
	"container/heap"
	"sort"
)

// nodeState is the settled shortest-path state of one graph vertex.
type nodeState struct {
	cost     uint32
	parents  []nodeID
	nextHops map[IPv4]bool
}

// candidate is one route to a prefix considered during RIB synthesis.
type candidate struct {
	origin       RouteOrigin
	prefix       Prefix
	external     bool
	e2           bool
	externalCost uint32
	cost         uint32
	nextHops     []IPv4
}

// areaSPF holds the stage-1 result for one area.
type areaSPF struct {
	areaID   AreaID
	states   map[nodeID]*nodeState
	prefixes map[Prefix]*candidate
}

func newAreaSPF(id AreaID) *areaSPF {
	return &areaSPF{
		areaID:   id,
		states:   make(map[nodeID]*nodeState),
		prefixes: make(map[Prefix]*candidate),
	}
}

func (s *areaSPF) state(n nodeID) *nodeState {
	st, ok := s.states[n]
	if !ok {
		st = &nodeState{cost: MetricInfinity, nextHops: make(map[IPv4]bool)}
		s.states[n] = st
	}
	return st
}

// dijkstraEntry is the heap payload used by the priority queue.
type dijkstraEntry struct {
	node nodeID
	dist uint32
}

type dijkstraHeap []dijkstraEntry

func (h dijkstraHeap) Len() int            { return len(h) }
func (h dijkstraHeap) Less(i, j int) bool  { return h[i].dist < h[j].dist }
func (h dijkstraHeap) Swap(i, j int)       { h[i], h[j] = h[j], h[i] }
func (h *dijkstraHeap) Push(x interface{}) { *h = append(*h, x.(dijkstraEntry)) }
func (h *dijkstraHeap) Pop() interface{} {
	old := *h
	n := len(old)
	item := old[n-1]
	*h = old[:n-1]
	return item
}

// runIntraArea executes RFC 2328 §16.1 stage 1 for one area rooted at the
// local router. It returns nil when the root has no active Router-LSA in the
// area. All equal-cost parent paths are retained and their next-hop sets are
// inherited so the resulting routes carry full ECMP next-hop information.
func runIntraArea(a *Area, root RouterID) *areaSPF {
	g := buildAreaGraph(a)
	rootNode := nodeID{kind: nodeRouter, id: root}
	if !g.nodes[rootNode] {
		return nil
	}

	spf := newAreaSPF(a.ID)
	rootState := spf.state(rootNode)
	rootState.cost = 0

	// Pass 1: settle minimum costs and record every equal-cost parent.
	pq := &dijkstraHeap{{node: rootNode, dist: 0}}
	heap.Init(pq)
	for pq.Len() > 0 {
		entry := heap.Pop(pq).(dijkstraEntry)
		current := spf.state(entry.node)
		if entry.dist > current.cost {
			continue
		}
		for _, e := range g.edges[entry.node] {
			neighbor := spf.state(e.to)
			newDist := current.cost + e.cost
			switch {
			case newDist < neighbor.cost:
				neighbor.cost = newDist
				neighbor.parents = []nodeID{entry.node}
				heap.Push(pq, dijkstraEntry{node: e.to, dist: newDist})
			case newDist == neighbor.cost && !hasParent(neighbor.parents, entry.node):
				neighbor.parents = append(neighbor.parents, entry.node)
			}
		}
	}

	// Pass 2: derive next-hop sets by walking vertices in non-decreasing
	// distance, unioning equal-cost parents' next hops (RFC §16.1 steps 3-5).
	rootState.nextHops = map[IPv4]bool{}
	settled := make([]nodeID, 0, len(spf.states))
	for n, st := range spf.states {
		if st.cost < MetricInfinity {
			settled = append(settled, n)
		}
	}
	sort.Slice(settled, func(i, j int) bool {
		if spf.states[settled[i]].cost != spf.states[settled[j]].cost {
			return spf.states[settled[i]].cost < spf.states[settled[j]].cost
		}
		return nodeLess(settled[i], settled[j])
	})

	for _, n := range settled {
		st := spf.states[n]
		if n == rootNode {
			continue
		}
		st.nextHops = make(map[IPv4]bool)
		for _, parent := range st.parents {
			for hop := range directNextHops(g, parent, n, rootNode, spf) {
				st.nextHops[hop] = true
			}
		}
	}

	collectIntraPrefixes(spf, a, root, g)
	return spf
}

// directNextHops resolves the immediate next-hop addresses for the parent ->
// child transition per RFC 2328 §16.1.1, with root-adjacent edges using the
// neighbor interface address and deeper edges inheriting the parent's set.
func directNextHops(g *areaGraph, parent, child, root nodeID, spf *areaSPF) map[IPv4]bool {
	if parent != root {
		// RFC 2328 §16.1.1: when crossing a transit network to reach the
		// destination router, the next hop is that router's own interface
		// address on the network; deeper hops otherwise inherit the parent's.
		if parent.kind == nodeNetwork {
			for _, e := range g.edges[parent] {
				if e.to == child && e.neighborHint != 0 {
					return map[IPv4]bool{e.neighborHint: true}
				}
			}
		}
		return spf.states[parent].nextHops
	}

	hops := make(map[IPv4]bool)
	for _, e := range g.edges[parent] {
		if e.to != child {
			continue
		}
		switch child.kind {
		case nodeRouter:
			if e.nextHopHint != 0 {
				hops[e.nextHopHint] = true
			} else {
				hops[e.localData] = true
			}
		case nodeNetwork:
			if e.localData != 0 {
				hops[e.localData] = true
			}
		}
	}
	if len(hops) == 0 {
		hops[IPv4(0)] = true
	}
	return hops
}

// collectIntraPrefixes turns settled stub links and transit networks into
// intra-area route candidates (RFC 2328 §16.1 step 2 and §16.5).
func collectIntraPrefixes(spf *areaSPF, a *Area, root RouterID, g *areaGraph) {
	rootNode := nodeID{kind: nodeRouter, id: root}

	for _, l := range a.lsdb.Active() {
		if l.Header.Type != RouterLSA {
			continue
		}
		routerNode := nodeID{kind: nodeRouter, id: l.Header.AdvRouter}
		st, reachable := spf.states[routerNode]
		if !reachable || st.cost >= MetricInfinity {
			continue
		}
		for _, link := range l.Router.Links {
			if link.Type != LinkStub {
				continue
			}
			pk := prefixKey(link.LinkID, link.LinkData)
			cost := st.cost + uint32(link.Metric)
			var hops []IPv4
			if routerNode == rootNode {
				hops = []IPv4{0}
			} else {
				hops = sortedHops(st.nextHops)
			}
			mergeIntraCandidate(spf, pk, cost, hops)
		}
	}

	for _, l := range a.lsdb.Active() {
		if l.Header.Type != NetworkLSA {
			continue
		}
		netNode := nodeID{kind: nodeNetwork, id: l.Header.AdvRouter}
		st, reachable := spf.states[netNode]
		if !reachable || st.cost >= MetricInfinity {
			continue
		}
		pk := prefixKey(l.Header.LSID, l.Network.NetworkMask)
		var hops []IPv4
		if netNode == rootNode || len(st.nextHops) == 0 {
			hops = []IPv4{0}
		} else {
			hops = sortedHops(st.nextHops)
		}
		mergeIntraCandidate(spf, pk, st.cost, hops)
	}
}

func mergeIntraCandidate(spf *areaSPF, pk Prefix, cost uint32, hops []IPv4) {
	existing, ok := spf.prefixes[pk]
	if !ok || cost < existing.cost {
		spf.prefixes[pk] = &candidate{
			origin:   OriginIntraArea,
			prefix:   pk,
			cost:     cost,
			nextHops: append([]IPv4(nil), hops...),
		}
		return
	}
	if cost == existing.cost {
		existing.nextHops = unionHops(existing.nextHops, hops)
	}
}

func hasParent(parents []nodeID, parent nodeID) bool {
	for _, p := range parents {
		if p == parent {
			return true
		}
	}
	return false
}

func unionHops(a, b []IPv4) []IPv4 {
	seen := make(map[IPv4]bool, len(a)+len(b))
	for _, h := range a {
		seen[h] = true
	}
	for _, h := range b {
		seen[h] = true
	}
	return sortedSet(seen)
}

func sortedHops(set map[IPv4]bool) []IPv4 {
	return sortedSet(set)
}

func sortedSet(set map[IPv4]bool) []IPv4 {
	out := make([]IPv4, 0, len(set))
	for h := range set {
		out = append(out, h)
	}
	sort.Slice(out, func(i, j int) bool { return uint32(out[i]) < uint32(out[j]) })
	return out
}
