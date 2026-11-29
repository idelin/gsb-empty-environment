package ospfv3

import (
	"cmp"
	"fmt"
	"net/netip"
	"slices"
)

// Route is an IPv6 prefix reachable through the intra-area SPF tree.
type Route struct {
	Prefix netip.Prefix
	Cost   uint32
	// NextHops is the complete equal-cost first-hop set.  It is empty for a
	// prefix local to the SPF root.
	NextHops []NextHop
	// PrefixOptions is the union of the PrefixOptions of the contributing
	// Intra-Area-Prefix-LSAs.
	PrefixOptions uint8
	// Sources lists the attached SPF vertices that advertised the prefix at
	// the winning cost.
	Sources []VertexID
}

// ComputeRoutes runs both SPF stages: it computes the topology tree rooted at
// root, then attaches the IPv6 prefixes carried by Intra-Area-Prefix-LSAs.
func ComputeRoutes(db *LSDB, root RouterID) ([]Route, error) {
	tree, err := ComputeSPF(db, root)
	if err != nil {
		return nil, err
	}
	return tree.Routes(db)
}

// Routes attaches Intra-Area-Prefix-LSAs to the vertices of this SPF tree.
// Prefixes that reference vertices outside the tree, prefixes with the NU bit
// set, and malformed entries are ignored.  If several LSAs announce the same
// IPv6 prefix, the lowest total cost wins and equal-cost next-hop sets are
// merged.
func (t *SPFTree) Routes(db *LSDB) ([]Route, error) {
	if t == nil {
		return nil, fmt.Errorf("ospfv3: nil SPF tree")
	}
	if db == nil {
		return nil, ErrNilLSDB
	}
	type aggregate struct {
		cost    uint32
		hops    map[NextHop]struct{}
		options uint8
		sources map[VertexID]struct{}
	}
	aggregates := make(map[netip.Prefix]*aggregate)

	for _, key := range db.Keys() {
		lsa, ok := db.get(key)
		if !ok || lsa.Age >= MaxAge || lsa.Type != LSATypeIntraAreaPrefix {
			continue
		}
		body, err := lsa.IntraAreaPrefixBody()
		if err != nil {
			continue
		}
		vertex, ok := t.prefixReference(body)
		if !ok {
			continue
		}
		spfVertex, ok := t.vertices[vertex]
		if !ok {
			continue
		}
		for _, prefix := range body.Prefixes {
			if prefix.Options&PrefixOptionNU != 0 {
				continue
			}
			if err := prefix.Validate(); err != nil {
				continue
			}
			metric := uint32(prefix.Metric)
			if prefix.Options&PrefixOptionLA != 0 {
				metric = 0
			}
			cost, ok := addCost(spfVertex.Distance, metric)
			if !ok {
				continue
			}
			key := prefix.Prefix.Masked()
			current, ok := aggregates[key]
			if !ok {
				current = &aggregate{
					cost:    cost,
					hops:    make(map[NextHop]struct{}),
					options: prefix.Options,
					sources: make(map[VertexID]struct{}),
				}
				for _, hop := range spfVertex.NextHops {
					current.hops[hop] = struct{}{}
				}
				current.sources[vertex] = struct{}{}
				aggregates[key] = current
				continue
			}
			switch {
			case cost < current.cost:
				current.cost = cost
				current.hops = make(map[NextHop]struct{}, len(spfVertex.NextHops))
				for _, hop := range spfVertex.NextHops {
					current.hops[hop] = struct{}{}
				}
				current.options = prefix.Options
				current.sources = map[VertexID]struct{}{vertex: {}}
			case cost == current.cost:
				for _, hop := range spfVertex.NextHops {
					current.hops[hop] = struct{}{}
				}
				current.options |= prefix.Options
				current.sources[vertex] = struct{}{}
			}
		}
	}

	routes := make([]Route, 0, len(aggregates))
	for prefix, aggregate := range aggregates {
		hops := make([]NextHop, 0, len(aggregate.hops))
		for hop := range aggregate.hops {
			hops = append(hops, hop)
		}
		slices.SortFunc(hops, compareNextHop)
		sources := make([]VertexID, 0, len(aggregate.sources))
		for source := range aggregate.sources {
			sources = append(sources, source)
		}
		slices.SortFunc(sources, compareVertexID)
		routes = append(routes, Route{
			Prefix:        prefix,
			Cost:          aggregate.cost,
			NextHops:      hops,
			PrefixOptions: aggregate.options,
			Sources:       sources,
		})
	}
	slices.SortFunc(routes, func(a, b Route) int {
		if c := a.Prefix.Addr().Compare(b.Prefix.Addr()); c != 0 {
			return c
		}
		return cmp.Compare(a.Prefix.Bits(), b.Prefix.Bits())
	})
	return routes, nil
}

// prefixReference maps an Intra-Area-Prefix-LSA reference to an SPF vertex.
// Router-LSA references identify the target through the Referenced
// Advertising Router; the Referenced Link State ID is zero in RFC 5340
// encodings.  The caller verifies that the returned vertex is in the tree.
func (t *SPFTree) prefixReference(body *IntraAreaPrefixLSA) (VertexID, bool) {
	switch body.ReferenceType {
	case LSATypeRouter:
		// RFC 5340 sets the Referenced Link State ID to 0 for Router-LSA
		// references; the target is identified by the Referenced Advertising
		// Router.  Accept a Router ID in either field for interoperability
		// with older or minimal encoders.
		target := body.ReferenceRouter
		if target == 0 && body.ReferenceLinkStateID != 0 {
			target = RouterID(body.ReferenceLinkStateID)
		}
		if target == 0 {
			return VertexID{}, false
		}
		if body.ReferenceLinkStateID != 0 && body.ReferenceLinkStateID != uint32(target) {
			return VertexID{}, false
		}
		return RouterVertex(target), true
	case LSATypeNetwork:
		return NetworkVertex(body.ReferenceRouter, body.ReferenceLinkStateID), true
	default:
		return VertexID{}, false
	}
}
