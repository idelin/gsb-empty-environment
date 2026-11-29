package ospfv3

import (
	"cmp"
	"container/heap"
	"errors"
	"fmt"
	"slices"
)

// ErrRootLSA is returned when the SPF root has no usable Router-LSA.
var ErrRootLSA = errors.New("ospfv3: SPF root Router-LSA not found")

// ErrNilLSDB is returned when an operation requires an LSDB but none was
// supplied.
var ErrNilLSDB = errors.New("ospfv3: nil LSDB")

// VertexType distinguishes the two vertex classes in the OSPFv3 intra-area
// topology graph.
type VertexType uint8

const (
	// VertexRouter is a router vertex, identified by Router ID.
	VertexRouter VertexType = 1
	// VertexNetwork is a transit network vertex, identified by the
	// Designated Router's Router ID and Interface ID.
	VertexNetwork VertexType = 2
)

func (t VertexType) String() string {
	switch t {
	case VertexRouter:
		return "router"
	case VertexNetwork:
		return "network"
	default:
		return "unknown"
	}
}

// VertexID identifies a vertex in the intra-area SPF graph.
type VertexID struct {
	Type VertexType
	// RouterID is the router's Router ID for router vertices.  For network
	// vertices it is the Designated Router's Router ID (the Network-LSA
	// Advertising Router).
	RouterID RouterID
	// InterfaceID is the Designated Router's Interface ID for network
	// vertices and zero for router vertices.
	InterfaceID uint32
}

// RouterVertex returns the VertexID of a router.
func RouterVertex(router RouterID) VertexID {
	return VertexID{Type: VertexRouter, RouterID: router}
}

// NetworkVertex returns the VertexID of a transit network.  drInterfaceID is
// the Network-LSA Link State ID and dr is its Advertising Router.
func NetworkVertex(dr RouterID, drInterfaceID uint32) VertexID {
	return VertexID{Type: VertexNetwork, RouterID: dr, InterfaceID: drInterfaceID}
}

func (v VertexID) String() string {
	if v.Type == VertexNetwork {
		return fmt.Sprintf("network(%s,%d)", v.RouterID, v.InterfaceID)
	}
	return fmt.Sprintf("router(%s)", v.RouterID)
}

// NextHop is one equal-cost first hop from the SPF root.
type NextHop struct {
	// Type is VertexRouter for point-to-point/virtual links and
	// VertexNetwork for transit-network links.
	Type VertexType
	// RouterID is the neighboring router, or the Designated Router for a
	// transit network.
	RouterID RouterID
	// InterfaceID is the local outgoing interface.
	InterfaceID uint32
	// NeighborInterfaceID is the neighbor's interface, or the Designated
	// Router's interface for a transit network.
	NeighborInterfaceID uint32
	// LinkType records how the first hop is reached.
	LinkType RouterLinkType
}

func (h NextHop) String() string {
	if h.Type == VertexNetwork {
		return fmt.Sprintf("via network dr=%s local-if=%d dr-if=%d", h.RouterID, h.InterfaceID, h.NeighborInterfaceID)
	}
	return fmt.Sprintf("via %s local-if=%d remote-if=%d", h.RouterID, h.InterfaceID, h.NeighborInterfaceID)
}

func compareNextHop(a, b NextHop) int {
	if c := cmp.Compare(a.Type, b.Type); c != 0 {
		return c
	}
	if c := cmp.Compare(uint32(a.RouterID), uint32(b.RouterID)); c != 0 {
		return c
	}
	if c := cmp.Compare(a.InterfaceID, b.InterfaceID); c != 0 {
		return c
	}
	if c := cmp.Compare(a.NeighborInterfaceID, b.NeighborInterfaceID); c != 0 {
		return c
	}
	return cmp.Compare(a.LinkType, b.LinkType)
}

func compareVertexID(a, b VertexID) int {
	if c := cmp.Compare(a.Type, b.Type); c != 0 {
		return c
	}
	if c := cmp.Compare(uint32(a.RouterID), uint32(b.RouterID)); c != 0 {
		return c
	}
	return cmp.Compare(a.InterfaceID, b.InterfaceID)
}

// SPFVertex is a vertex that was reached by the topology SPF.
type SPFVertex struct {
	ID       VertexID
	Distance uint32
	// NextHops is the complete set of equal-cost first hops from the root.
	// It is empty for the root itself.
	NextHops []NextHop
}

// SPFTree is the result of the first-stage topology SPF.
type SPFTree struct {
	Root     RouterID
	vertices map[VertexID]SPFVertex
	order    []VertexID
}

// Vertex returns a copy of the SPF vertex.
func (t *SPFTree) Vertex(id VertexID) (SPFVertex, bool) {
	if t == nil {
		return SPFVertex{}, false
	}
	v, ok := t.vertices[id]
	if !ok {
		return SPFVertex{}, false
	}
	v.NextHops = append([]NextHop(nil), v.NextHops...)
	return v, true
}

// RouterVertex returns the SPF vertex for a router.
func (t *SPFTree) RouterVertex(router RouterID) (SPFVertex, bool) {
	return t.Vertex(RouterVertex(router))
}

// NetworkVertex returns the SPF vertex for a transit network.
func (t *SPFTree) NetworkVertex(dr RouterID, drInterfaceID uint32) (SPFVertex, bool) {
	return t.Vertex(NetworkVertex(dr, drInterfaceID))
}

// Reachable reports whether the vertex is part of the SPF tree.
func (t *SPFTree) Reachable(id VertexID) bool {
	if t == nil {
		return false
	}
	_, ok := t.vertices[id]
	return ok
}

// Distance returns the shortest-path distance to a vertex.
func (t *SPFTree) Distance(id VertexID) (uint32, bool) {
	if t == nil {
		return InfiniteCost, false
	}
	v, ok := t.vertices[id]
	if !ok {
		return InfiniteCost, false
	}
	return v.Distance, true
}

// Vertices returns all reachable vertices in deterministic order.
func (t *SPFTree) Vertices() []SPFVertex {
	if t == nil {
		return nil
	}
	out := make([]SPFVertex, 0, len(t.order))
	for _, id := range t.order {
		v := t.vertices[id]
		v.NextHops = append([]NextHop(nil), v.NextHops...)
		out = append(out, v)
	}
	return out
}

// Len returns the number of reachable vertices.
func (t *SPFTree) Len() int {
	if t == nil {
		return 0
	}
	return len(t.vertices)
}

// ComputeSPF runs the first-stage OSPFv3 intra-area SPF rooted at root.  Only
// Router-LSAs and Network-LSAs are placed in the graph.  Every router link
// must be advertised in both directions; IP prefixes are not considered at
// this stage.
func ComputeSPF(db *LSDB, root RouterID) (*SPFTree, error) {
	if db == nil {
		return nil, ErrNilLSDB
	}
	if !db.hasUsableRouterLSA(root) {
		return nil, fmt.Errorf("%w: %s", ErrRootLSA, root)
	}
	graph, err := buildSPFGraph(db)
	if err != nil {
		return nil, err
	}
	if _, ok := graph.routers[root]; !ok {
		return nil, fmt.Errorf("%w: %s", ErrRootLSA, root)
	}
	rootVertex := RouterVertex(root)
	dist := runDijkstra(graph, rootVertex)
	hopSets := collectNextHops(graph, rootVertex, dist)

	ids := make([]VertexID, 0, len(dist))
	for id := range dist {
		ids = append(ids, id)
	}
	slices.SortFunc(ids, compareVertexID)
	tree := &SPFTree{
		Root:     root,
		vertices: make(map[VertexID]SPFVertex, len(ids)),
		order:    ids,
	}
	for _, id := range ids {
		hops := make([]NextHop, 0, len(hopSets[id]))
		for hop := range hopSets[id] {
			hops = append(hops, hop)
		}
		slices.SortFunc(hops, compareNextHop)
		tree.vertices[id] = SPFVertex{ID: id, Distance: dist[id], NextHops: hops}
	}
	return tree, nil
}

type spfEdge struct {
	to       VertexID
	cost     uint32
	hop      NextHop
	hopValid bool
}

type spfGraph struct {
	routers  map[RouterID]*RouterLSA
	networks map[LSAKey]*NetworkLSA
	edges    map[VertexID][]spfEdge
	vertices []VertexID
}

func buildSPFGraph(db *LSDB) (*spfGraph, error) {
	g := &spfGraph{
		routers:  make(map[RouterID]*RouterLSA),
		networks: make(map[LSAKey]*NetworkLSA),
		edges:    make(map[VertexID][]spfEdge),
	}
	keys := db.Keys()
	for _, key := range keys {
		lsa, ok := db.get(key)
		if !ok || lsa.Age >= MaxAge {
			continue
		}
		switch lsa.Type {
		case LSATypeRouter:
			body, err := lsa.RouterBody()
			if err != nil {
				continue
			}
			if existing, ok := g.routers[lsa.AdvertisingRouter]; ok {
				existing.Links = append(existing.Links, body.Links...)
			} else {
				g.routers[lsa.AdvertisingRouter] = body
			}
		case LSATypeNetwork:
			body, err := lsa.NetworkBody()
			if err != nil {
				continue
			}
			g.networks[key] = body
		}
	}
	for router := range g.routers {
		g.vertices = append(g.vertices, RouterVertex(router))
	}
	for _, key := range keys {
		lsa, ok := db.get(key)
		if !ok || lsa.Age >= MaxAge || lsa.Type != LSATypeNetwork {
			continue
		}
		g.vertices = append(g.vertices, NetworkVertex(lsa.AdvertisingRouter, lsa.LinkStateID))
	}
	slices.SortFunc(g.vertices, compareVertexID)

	for _, id := range g.vertices {
		if id.Type != VertexRouter {
			continue
		}
		body := g.routers[id.RouterID]
		usedBack := make(map[RouterID]map[int]bool)
		for _, link := range body.Links {
			switch link.Type {
			case LinkTypePointToPoint, LinkTypeVirtualLink:
				neighbor, ok := g.routers[link.NeighborRouterID]
				if !ok || link.NeighborRouterID == id.RouterID {
					continue
				}
				used := usedBack[link.NeighborRouterID]
				if used == nil {
					used = make(map[int]bool)
					usedBack[link.NeighborRouterID] = used
				}
				matched := false
				for i, back := range neighbor.Links {
					if used[i] {
						continue
					}
					if back.Type != link.Type {
						continue
					}
					if !bidirectionalMatch(id.RouterID, link, back) {
						continue
					}
					used[i] = true
					matched = true
					break
				}
				if !matched {
					continue
				}
				g.edges[id] = append(g.edges[id], spfEdge{
					to:   RouterVertex(link.NeighborRouterID),
					cost: uint32(link.Metric),
					hop: NextHop{
						Type:                VertexRouter,
						RouterID:            link.NeighborRouterID,
						InterfaceID:         link.InterfaceID,
						NeighborInterfaceID: link.NeighborInterfaceID,
						LinkType:            link.Type,
					},
					hopValid: true,
				})
			case LinkTypeTransitNetwork:
				netKey := LSAKey{
					Type:              LSATypeNetwork,
					LinkStateID:       link.NeighborInterfaceID,
					AdvertisingRouter: link.NeighborRouterID,
				}
				network, ok := g.networks[netKey]
				if !ok || !networkHasRouter(network, id.RouterID) {
					continue
				}
				g.edges[id] = append(g.edges[id], spfEdge{
					to:   NetworkVertex(link.NeighborRouterID, link.NeighborInterfaceID),
					cost: uint32(link.Metric),
					hop: NextHop{
						Type:                VertexNetwork,
						RouterID:            link.NeighborRouterID,
						InterfaceID:         link.InterfaceID,
						NeighborInterfaceID: link.NeighborInterfaceID,
						LinkType:            LinkTypeTransitNetwork,
					},
					hopValid: true,
				})
			}
		}
	}

	for _, id := range g.vertices {
		if id.Type != VertexNetwork {
			continue
		}
		netKey := LSAKey{
			Type:              LSATypeNetwork,
			LinkStateID:       id.InterfaceID,
			AdvertisingRouter: id.RouterID,
		}
		network := g.networks[netKey]
		seen := make(map[RouterID]struct{}, len(network.AttachedRouters))
		for _, attached := range network.AttachedRouters {
			if _, dup := seen[attached]; dup {
				continue
			}
			seen[attached] = struct{}{}
			body, ok := g.routers[attached]
			if !ok {
				continue
			}
			if !routerReferencesNetwork(body, id.RouterID, id.InterfaceID) {
				continue
			}
			g.edges[id] = append(g.edges[id], spfEdge{
				to:   RouterVertex(attached),
				cost: 0,
			})
		}
	}
	return g, nil
}

func networkHasRouter(network *NetworkLSA, router RouterID) bool {
	if network == nil {
		return false
	}
	for _, attached := range network.AttachedRouters {
		if attached == router {
			return true
		}
	}
	return false
}

func routerReferencesNetwork(router *RouterLSA, dr RouterID, drInterfaceID uint32) bool {
	if router == nil {
		return false
	}
	for _, link := range router.Links {
		if link.Type != LinkTypeTransitNetwork {
			continue
		}
		if link.NeighborRouterID == dr && link.NeighborInterfaceID == drInterfaceID {
			return true
		}
	}
	return false
}

// bidirectionalMatch verifies that back is the reverse of out.  Interface IDs
// are compared when both sides advertise them; all-zero IDs fall back to a
// Router-ID-only match, which is useful for minimal LSAs.
func bidirectionalMatch(from RouterID, out, back RouterLink) bool {
	if back.NeighborRouterID != from {
		return false
	}
	if out.NeighborInterfaceID != 0 && back.InterfaceID != 0 &&
		back.InterfaceID != out.NeighborInterfaceID {
		return false
	}
	if out.InterfaceID != 0 && back.NeighborInterfaceID != 0 &&
		back.NeighborInterfaceID != out.InterfaceID {
		return false
	}
	return true
}

type distanceItem struct {
	id   VertexID
	dist uint32
}

type distanceHeap []distanceItem

func (h distanceHeap) Len() int { return len(h) }
func (h distanceHeap) Less(i, j int) bool {
	if h[i].dist != h[j].dist {
		return h[i].dist < h[j].dist
	}
	return compareVertexID(h[i].id, h[j].id) < 0
}
func (h distanceHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *distanceHeap) Push(x any)   { *h = append(*h, x.(distanceItem)) }
func (h *distanceHeap) Pop() any {
	old := *h
	n := len(old)
	item := old[n-1]
	*h = old[:n-1]
	return item
}

func runDijkstra(g *spfGraph, root VertexID) map[VertexID]uint32 {
	dist := map[VertexID]uint32{root: 0}
	settled := make(map[VertexID]bool)
	pq := &distanceHeap{{id: root, dist: 0}}
	heap.Init(pq)
	for pq.Len() > 0 {
		item := heap.Pop(pq).(distanceItem)
		if settled[item.id] || item.dist != dist[item.id] {
			continue
		}
		settled[item.id] = true
		for _, edge := range g.edges[item.id] {
			next, ok := addCost(item.dist, edge.cost)
			if !ok {
				continue
			}
			old, seen := dist[edge.to]
			if !seen || next < old {
				dist[edge.to] = next
				heap.Push(pq, distanceItem{id: edge.to, dist: next})
			}
		}
	}
	return dist
}

func collectNextHops(g *spfGraph, root VertexID, dist map[VertexID]uint32) map[VertexID]map[NextHop]struct{} {
	hops := make(map[VertexID]map[NextHop]struct{}, len(dist))
	for id := range dist {
		hops[id] = make(map[NextHop]struct{})
	}
	queue := []VertexID{root}
	queued := map[VertexID]bool{root: true}
	for len(queue) > 0 {
		u := queue[0]
		queue = queue[1:]
		queued[u] = false
		du := dist[u]
		for _, edge := range g.edges[u] {
			dv, ok := dist[edge.to]
			if !ok || edge.to == root {
				continue
			}
			next, ok := addCost(du, edge.cost)
			if !ok || next != dv {
				continue
			}
			var changed bool
			if u == root {
				if !edge.hopValid {
					continue
				}
				changed = addNextHop(hops[edge.to], edge.hop)
			} else {
				changed = mergeNextHops(hops[edge.to], hops[u])
			}
			if changed && !queued[edge.to] {
				queue = append(queue, edge.to)
				queued[edge.to] = true
			}
		}
	}
	return hops
}

func addNextHop(set map[NextHop]struct{}, hop NextHop) bool {
	if _, ok := set[hop]; ok {
		return false
	}
	set[hop] = struct{}{}
	return true
}

func mergeNextHops(dst, src map[NextHop]struct{}) bool {
	changed := false
	for hop := range src {
		if addNextHop(dst, hop) {
			changed = true
		}
	}
	return changed
}

func addCost(a, b uint32) (uint32, bool) {
	if a == InfiniteCost || b > InfiniteCost-a {
		return InfiniteCost, false
	}
	return a + b, true
}
