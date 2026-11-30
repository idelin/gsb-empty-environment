package ospf

import "sort"

// Area is one OSPF area's LSDB together with area-wide attributes.
type Area struct {
	ID   AreaID
	Stub bool
	lsdb *LSDB
}

// Topology is the multi-area OSPF domain on which SPF runs. Type 5
// AS-External LSAs are stored in the shared external LSDB (RFC 2328 stores
// them identically on all non-stub areas).
type Topology struct {
	areas     map[AreaID]*Area
	areaOrder []AreaID
	external  *LSDB
}

// NewTopology creates an empty topology.
func NewTopology() *Topology {
	return &Topology{
		areas:    make(map[AreaID]*Area),
		external: NewLSDB(),
	}
}

// AddArea registers an area in deterministic order. Re-adding an existing
// area returns the existing instance.
func (t *Topology) AddArea(id AreaID, stub bool) *Area {
	if a, ok := t.areas[id]; ok {
		return a
	}
	a := &Area{ID: id, Stub: stub, lsdb: NewLSDB()}
	t.areas[id] = a
	t.areaOrder = append(t.areaOrder, id)
	return a
}

// Area returns a registered area.
func (t *Topology) Area(id AreaID) (*Area, bool) {
	a, ok := t.areas[id]
	return a, ok
}

// AreaIDs returns area IDs in registration order.
func (t *Topology) AreaIDs() []AreaID {
	return append([]AreaID(nil), t.areaOrder...)
}

// Database returns the area LSDB.
func (a *Area) Database() *LSDB { return a.lsdb }

// ExternalDatabase returns the domain-wide AS-External (Type 5) LSDB.
func (t *Topology) ExternalDatabase() *LSDB { return t.external }

// AdvanceAll moves the virtual clock of every LSDB forward by seconds and
// returns the union of LSAs that crossed into MaxAge (flush candidates).
func (t *Topology) AdvanceAll(seconds uint16) []*LSA {
	var flushed []*LSA
	flushed = append(flushed, t.external.Advance(seconds)...)
	for _, id := range t.areaOrder {
		flushed = append(flushed, t.areas[id].lsdb.Advance(seconds)...)
	}
	return flushed
}

// nodeKind distinguishes router vertices from transit network vertices in
// the area shortest-path tree.
type nodeKind uint8

const (
	nodeRouter nodeKind = iota
	nodeNetwork
)

// nodeID names a vertex of the area directed graph.
type nodeID struct {
	kind nodeKind
	id   RouterID
}

// edge is a directed, costed link between two graph vertices.
type edge struct {
	from nodeID
	to   nodeID
	cost uint32
	// localData is the advertising router's own interface IPv4 address
	// (Link Data for point-to-point links); zero for network-originated edges.
	localData IPv4
	// nextHopHint is the neighbor interface address used as the immediate
	// next hop when this edge leaves the root router.
	nextHopHint IPv4
	// neighborHint carries the destination router's interface address on a
	// transit network, used for the network -> router next hop per RFC
	// 2328 §16.1.1; it is zero for other edge kinds.
	neighborHint IPv4
}

// areaGraph is the validated directed graph of one area: only symmetrically
// advertised adjacencies survive construction.
type areaGraph struct {
	areaID AreaID
	nodes  map[nodeID]bool
	edges  map[nodeID][]edge
}

func newAreaGraph(id AreaID) *areaGraph {
	return &areaGraph{areaID: id, nodes: make(map[nodeID]bool), edges: make(map[nodeID][]edge)}
}

func (g *areaGraph) addNode(n nodeID) { g.nodes[n] = true }

func (g *areaGraph) addEdge(e edge) {
	g.addNode(e.from)
	g.addNode(e.to)
	for _, existing := range g.edges[e.from] {
		if existing.to == e.to {
			return
		}
	}
	g.edges[e.from] = append(g.edges[e.from], e)
}

// buildAreaGraph constructs the RFC 2328 §16.1 directed graph from active
// (non-MaxAge) Type 1 and Type 2 LSAs. Point-to-point and transit adjacencies
// require symmetric confirmation in both directions; a one-way claim is
// ignored entirely. Stub links carry no graph edges.
func buildAreaGraph(a *Area) *areaGraph {
	g := newAreaGraph(a.ID)

	var routerLSAs []*LSA
	var networkLSAs []*LSA
	for _, l := range a.lsdb.Active() {
		switch l.Header.Type {
		case RouterLSA:
			routerLSAs = append(routerLSAs, l)
		case NetworkLSA:
			networkLSAs = append(networkLSAs, l)
		}
	}

	// Index Network-LSAs by the designated router (their Advertising Router).
	netByDR := make(map[RouterID]*LSA, len(networkLSAs))
	for _, l := range networkLSAs {
		netByDR[l.Header.AdvRouter] = l
		g.addNode(nodeID{kind: nodeNetwork, id: l.Header.AdvRouter})
	}

	routerByID := make(map[RouterID]*LSA, len(routerLSAs))
	for _, l := range routerLSAs {
		routerByID[l.Header.AdvRouter] = l
		g.addNode(nodeID{kind: nodeRouter, id: l.Header.AdvRouter})
	}

	// Router-originated adjacencies. Symmetry is proven against either the
	// neighbor's Router-LSA (point-to-point) or the DR's Network-LSA
	// (transit network).
	for _, l := range routerLSAs {
		src := nodeID{kind: nodeRouter, id: l.Header.AdvRouter}
		for _, link := range l.Router.Links {
			cost := uint32(link.Metric)
			switch link.Type {
			case LinkPointToPoint, LinkVirtual:
				neighbor := RouterID(link.LinkID)
				neighborLSA, ok := routerByID[neighbor]
				if !ok || !routerClaimsPeer(neighborLSA, l.Header.AdvRouter, link.Type) {
					continue
				}
				reverse := findRouterLink(neighborLSA, l.Header.AdvRouter, link.Type)
				g.addEdge(edge{
					from:        src,
					to:          nodeID{kind: nodeRouter, id: neighbor},
					cost:        cost,
					localData:   IPv4(link.LinkData),
					nextHopHint: IPv4(reverse.LinkData),
				})

			case LinkTransit:
				dr := RouterID(link.LinkID)
				netLSA, ok := netByDR[dr]
				if !ok || !networkContains(netLSA, l.Header.AdvRouter) {
					continue
				}
				g.addEdge(edge{
					from:      src,
					to:        nodeID{kind: nodeNetwork, id: dr},
					cost:      cost,
					localData: IPv4(link.LinkData),
				})

			case LinkStub:
				// Prefix-only link; no directional graph edge.
			}
		}
	}

	// Network-LSA-originated edges: the DR lists every attached router, and
	// each router->DR transit edge above must already exist for the reverse
	// network->router edge to be admitted (RFC 2328 §16.1 step 2).
	for _, l := range networkLSAs {
		netNode := nodeID{kind: nodeNetwork, id: l.Header.AdvRouter}
		for _, attached := range sortedRouters(l.Network.Attached) {
			if attached == l.Header.AdvRouter {
				continue
			}
			routerLSA, ok := routerByID[attached]
			if !ok {
				continue
			}
			link := findTransitLink(routerLSA, l.Header.AdvRouter)
			if link == nil {
				continue
			}
			g.addEdge(edge{
				from:         netNode,
				to:           nodeID{kind: nodeRouter, id: attached},
				cost:         uint32(link.Metric),
				neighborHint: IPv4(link.LinkData),
			})
		}
	}

	return g
}

func routerClaimsPeer(l *LSA, peer RouterID, linkType uint8) bool {
	return findRouterLink(l, peer, linkType) != nil
}

func findRouterLink(l *LSA, peer RouterID, linkType uint8) *RouterLink {
	if l == nil || l.Router == nil {
		return nil
	}
	for i := range l.Router.Links {
		link := &l.Router.Links[i]
		if (link.Type == LinkPointToPoint || link.Type == LinkVirtual) &&
			link.Type == linkType && RouterID(link.LinkID) == peer {
			return link
		}
	}
	return nil
}

func findTransitLink(l *LSA, dr RouterID) *RouterLink {
	if l == nil || l.Router == nil {
		return nil
	}
	for i := range l.Router.Links {
		link := &l.Router.Links[i]
		if link.Type == LinkTransit && RouterID(link.LinkID) == dr {
			return link
		}
	}
	return nil
}

func networkContains(l *LSA, r RouterID) bool {
	for _, attached := range l.Network.Attached {
		if attached == r {
			return true
		}
	}
	return false
}

func sortedRouters(routers []RouterID) []RouterID {
	out := append([]RouterID(nil), routers...)
	sort.Slice(out, func(i, j int) bool { return uint32(out[i]) < uint32(out[j]) })
	return out
}

func nodeLess(a, b nodeID) bool {
	if a.kind != b.kind {
		return a.kind < b.kind
	}
	return uint32(a.id) < uint32(b.id)
}
