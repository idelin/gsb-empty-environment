package ospf

import "sort"

// RouteOrigin is the four-level OSPF preference used when multiple
// protocols source the same prefix. Lower numbers win.
type RouteOrigin uint8

const (
	// OriginIntraArea is an intra-area route (Router/Network-LSA derived).
	OriginIntraArea RouteOrigin = 1
	// OriginInterArea is an inter-area route (Type 3 Summary-LSA).
	OriginInterArea RouteOrigin = 2
	// OriginExternalType1 is an AS-external Type-1 metric route.
	OriginExternalType1 RouteOrigin = 3
	// OriginExternalType2 is an AS-external Type-2 metric route.
	OriginExternalType2 RouteOrigin = 4
)

// String returns the RFC terminology for the origin.
func (o RouteOrigin) String() string {
	switch o {
	case OriginIntraArea:
		return "intra-area"
	case OriginInterArea:
		return "inter-area"
	case OriginExternalType1:
		return "external-type-1"
	case OriginExternalType2:
		return "external-type-2"
	default:
		return "unknown"
	}
}

// Route is one deterministic RIB entry.
type Route struct {
	Prefix Prefix
	Origin RouteOrigin
	// Cost is the route's total metric. For Type-2 external routes it is
	// the internal cost to the ASBR/forwarding address; ExternalMetric then
	// carries the unchanged external metric of the (ExternalCost,
	// InternalCost) comparison tuple.
	Cost uint32
	// ExternalMetric is zero for non-external routes.
	ExternalMetric uint32
	NextHops       []IPv4
}

// RIB is the synthesized routing information base.
type RIB struct {
	Routes []Route
	index  map[Prefix]int
}

// ComputeRIB runs the full RFC 2328 §16 two-phase calculation over the
// multi-area topology as seen from local and returns the deterministic
// forwarding table. MaxAge LSAs are excluded because only active LSDB
// contents are consulted.
func ComputeRIB(t *Topology, local RouterID) *RIB {
	results := make(map[AreaID]*areaSPF)
	for _, id := range t.areaOrder {
		if res := runIntraArea(t.areas[id], local); res != nil {
			results[id] = res
		}
	}

	global := make(map[Prefix]*candidate)

	// Stage 1 output: intra-area prefixes from every attached area.
	for _, id := range t.areaOrder {
		res, ok := results[id]
		if !ok {
			continue
		}
		for pk, cand := range res.prefixes {
			mergeCandidate(global, pk, cand)
		}
	}

	// Stage 2a: inter-area routes from Type 3 Summary-LSAs.
	for _, id := range t.areaOrder {
		res, ok := results[id]
		if !ok {
			continue
		}
		area := t.areas[id]
		for _, l := range area.lsdb.Active() {
			if l.Header.Type != SummaryLSA || l.Header.AdvRouter == local {
				continue
			}
			advNode := nodeID{kind: nodeRouter, id: l.Header.AdvRouter}
			st, reachable := res.states[advNode]
			if !reachable || st.cost >= MetricInfinity {
				continue
			}
			pk := prefixKey(l.Header.LSID, l.Summary.NetworkMask)
			mergeCandidate(global, pk, &candidate{
				origin:   OriginInterArea,
				prefix:   pk,
				cost:     st.cost + l.Summary.Metric,
				nextHops: sortedHops(st.nextHops),
			})
		}
	}

	// Stage 2b: AS-external routes from Type 5 LSAs, resolved only through
	// non-stub attached areas.
	eligibleAreas := make([]AreaID, 0, len(t.areaOrder))
	for _, id := range t.areaOrder {
		if _, ok := results[id]; ok && !t.areas[id].Stub {
			eligibleAreas = append(eligibleAreas, id)
		}
	}
	if len(eligibleAreas) > 0 {
		for _, l := range t.external.Active() {
			if l.Header.Type != ASExternalLSA || l.Header.AdvRouter == local {
				continue
			}
			cand, ok := buildExternalCandidate(t, results, eligibleAreas, global, l)
			if !ok {
				continue
			}
			mergeCandidate(global, cand.prefix, cand)
		}
	}

	return buildRIB(global)
}

// buildExternalCandidate resolves an AS-External LSA to a route candidate,
// including forwarding-address recursion and Type 4 ASBR summary handling.
func buildExternalCandidate(
	t *Topology,
	results map[AreaID]*areaSPF,
	eligibleAreas []AreaID,
	global map[Prefix]*candidate,
	l *LSA,
) (*candidate, bool) {
	data := l.External
	pk := prefixKey(l.Header.LSID, data.NetworkMask)

	var internalCost uint32
	var hops []IPv4

	if data.ForwardingAddress != 0 {
		// Non-zero forwarding address: recursively LPM-resolve it against the
		// already computed intra/inter routes (RFC 2328 §16.4 step 4).
		faRoute, ok := longestMatch(global, data.ForwardingAddress)
		if !ok {
			return nil, false
		}
		internalCost = faRoute.cost
		hops = append([]IPv4(nil), faRoute.nextHops...)
	} else {
		internalCost, hops = resolveASBR(t, results, eligibleAreas, l.Header.AdvRouter)
		if hops == nil {
			return nil, false
		}
	}

	origin := OriginExternalType1
	cost := internalCost + data.ExternalMetric
	if data.E2 {
		origin = OriginExternalType2
		// Type-2 comparison tuple is (external metric, internal cost); keep
		// the internal cost in Cost and the external metric separate.
		cost = internalCost
	}

	return &candidate{
		origin:       origin,
		prefix:       pk,
		external:     true,
		e2:           data.E2,
		externalCost: data.ExternalMetric,
		cost:         cost,
		nextHops:     hops,
	}, true
}

// resolveASBR finds the minimum internal cost to an ASBR either through a
// direct intra-area path or through a Type 4 ASBR summary across an ABR, and
// returns the union of equal-cost next-hop sets.
func resolveASBR(
	t *Topology,
	results map[AreaID]*areaSPF,
	eligibleAreas []AreaID,
	asbr RouterID,
) (uint32, []IPv4) {
	bestCost := uint32(MetricInfinity)
	bestHops := make(map[IPv4]bool)

	consider := func(cost uint32, nextHops []IPv4) {
		if cost < bestCost {
			bestCost = cost
			bestHops = make(map[IPv4]bool)
			for _, h := range nextHops {
				bestHops[h] = true
			}
		} else if cost == bestCost {
			for _, h := range nextHops {
				bestHops[h] = true
			}
		}
	}

	for _, id := range eligibleAreas {
		res := results[id]
		if st, ok := res.states[nodeID{kind: nodeRouter, id: asbr}]; ok && st.cost < MetricInfinity {
			consider(st.cost, sortedHops(st.nextHops))
		}

		area := t.areas[id]
		for _, l := range area.lsdb.Active() {
			if l.Header.Type != ASBRSummaryLSA || RouterID(l.Header.LSID) != asbr ||
				l.Header.AdvRouter == asbr {
				continue
			}
			abrNode := nodeID{kind: nodeRouter, id: l.Header.AdvRouter}
			st, ok := res.states[abrNode]
			if !ok || st.cost >= MetricInfinity {
				continue
			}
			consider(st.cost+l.Summary.Metric, sortedHops(st.nextHops))
		}
	}

	if bestCost >= MetricInfinity {
		return bestCost, nil
	}
	return bestCost, sortedHops(bestHops)
}

// mergeCandidate applies the four-level preference and per-origin tie rules.
func mergeCandidate(global map[Prefix]*candidate, pk Prefix, cand *candidate) {
	old, ok := global[pk]
	if !ok {
		global[pk] = cloneCandidate(cand)
		return
	}
	if cand.origin != old.origin {
		// The four-level preference is absolute: a higher-preference origin
		// (smaller enum) always wins regardless of insertion/map order.
		if cand.origin <= old.origin {
			global[pk] = cloneCandidate(cand)
		}
		return
	}

	better := false
	if cand.e2 {
		better = cand.externalCost < old.externalCost ||
			(cand.externalCost == old.externalCost && cand.cost < old.cost)
	} else {
		better = cand.cost < old.cost
	}

	if better {
		global[pk] = cloneCandidate(cand)
		return
	}

	equal := cand.externalCost == old.externalCost && cand.cost == old.cost
	if equal {
		old.nextHops = unionHops(old.nextHops, cand.nextHops)
	}
}

func longestMatch(global map[Prefix]*candidate, addr IPv4) (*candidate, bool) {
	var best *candidate
	bestLen := uint8(0)
	for pk, cand := range global {
		if !pk.Contains(addr) {
			continue
		}
		length := MaskLen(pk.Mask)
		if best == nil || length > bestLen ||
			(length == bestLen && uint32(pk.Network) < uint32(best.prefix.Network)) {
			best = cand
			bestLen = length
		}
	}
	return best, best != nil
}

func buildRIB(global map[Prefix]*candidate) *RIB {
	prefixes := make([]Prefix, 0, len(global))
	for pk := range global {
		prefixes = append(prefixes, pk)
	}
	sort.Slice(prefixes, func(i, j int) bool {
		if uint32(prefixes[i].Network) != uint32(prefixes[j].Network) {
			return uint32(prefixes[i].Network) < uint32(prefixes[j].Network)
		}
		return uint32(prefixes[i].Mask) < uint32(prefixes[j].Mask)
	})

	rib := &RIB{index: make(map[Prefix]int, len(prefixes))}
	for _, pk := range prefixes {
		cand := global[pk]
		route := Route{
			Prefix:         pk,
			Origin:         cand.origin,
			Cost:           cand.cost,
			ExternalMetric: cand.externalCost,
			NextHops:       append([]IPv4(nil), cand.nextHops...),
		}
		rib.index[pk] = len(rib.Routes)
		rib.Routes = append(rib.Routes, route)
	}
	return rib
}

// Lookup performs a longest-prefix-match forwarding lookup.
func (r *RIB) Lookup(addr IPv4) *Route {
	best := -1
	bestLen := uint8(0)
	for i := range r.Routes {
		route := &r.Routes[i]
		if !route.Prefix.Contains(addr) {
			continue
		}
		length := MaskLen(route.Prefix.Mask)
		if best == -1 || length > bestLen {
			best = i
			bestLen = length
		}
	}
	if best == -1 {
		return nil
	}
	route := r.Routes[best]
	return &route
}

func cloneCandidate(c *candidate) *candidate {
	cp := *c
	cp.nextHops = append([]IPv4(nil), c.nextHops...)
	return &cp
}
