package isis

import (
	"container/heap"
	"fmt"
	"net/netip"
	"sort"
)

// Route is one installed prefix or the L1 default route toward an ATT exit.
type Route struct {
	Prefix     netip.Prefix
	Metric     uint32
	NextHop    SystemID
	NextHopLSP LSPID
	ExitLSP    LSPID
	// Level is the RIB into which the route is installed.
	Level Level
	// SourceLevel is the level that originated the reachability.
	SourceLevel Level
	// UpDown is the RFC 5302 up/down bit.  A route leaked from L2 to L1 is
	// always installed with UpDown=true.
	UpDown bool
	// Default denotes the zero-prefix fallback via the nearest ATT router.
	Default bool
}

// RouteTable is the result of L1/L2 SPF and route-leaking policy.
type RouteTable struct {
	Local   SystemID
	Level1  []Route
	Level2  []Route
	Default *Route
}

// LookupPrefix performs an exact-prefix lookup, preferring the Level-1 RIB.
func (rt *RouteTable) LookupPrefix(prefix netip.Prefix) (Route, bool) {
	if rt == nil || !prefix.IsValid() {
		return Route{}, false
	}
	prefix = prefix.Masked()
	if route, ok := bestExact(rt.Level1, prefix); ok {
		return route, true
	}
	return bestExact(rt.Level2, prefix)
}

// Lookup performs longest-prefix matching.  If no prefix matches, it falls back
// to the nearest-ATT default route produced for an L1-only router.
func (rt *RouteTable) Lookup(addr netip.Addr) (Route, bool) {
	if rt == nil || !addr.IsValid() {
		return Route{}, false
	}
	l1, l1OK := longestMatch(rt.Level1, addr)
	l2, l2OK := longestMatch(rt.Level2, addr)
	switch {
	case l1OK && l2OK:
		if l1.Prefix.Bits() >= l2.Prefix.Bits() {
			return l1, true
		}
		return l2, true
	case l1OK:
		return l1, true
	case l2OK:
		return l2, true
	case rt.Default != nil:
		return *rt.Default, true
	default:
		return Route{}, false
	}
}

// ComputeRoutes runs independent SPF for the non-empty L1 and L2 databases.
//
// If both levels are present, the router acts as an L1/L2 boundary:
//   - reachable L2 prefixes are leaked into the L1 RIB with Up/Down=1, unless
//     an intra-area L1 route for the same prefix already exists;
//   - L1 reachability may be summarized into L2, but SummarizeL1ToL2 forcibly
//     drops every Up/Down=1 route, preventing a leaked prefix from looping
//     back into the backbone.
//
// For an L1-only database, the table's Default route points at the nearest
// reachable LSP with the Attached bit set.
func ComputeRoutes(local SystemID, l1, l2 *LSDB) *RouteTable {
	table := &RouteTable{Local: local}
	l1Routes, l1State := computeLevelRoutes(local, l1, Level1)
	l2Routes, l2State := computeLevelRoutes(local, l2, Level2)

	table.Level1 = append(table.Level1, l1Routes...)
	table.Level2 = append(table.Level2, l2Routes...)

	if l1State != nil {
		if nearest := nearestAttached(l1State); nearest != nil {
			table.Default = nearest
		}
	}

	if l1State != nil && l2State != nil {
		baseL1 := append([]Route(nil), table.Level1...)
		for _, leaked := range LeakL2ToL1(table.Level2) {
			mergeRoute(&table.Level1, leaked)
		}
		for _, summarized := range SummarizeL1ToL2(baseL1) {
			mergeRoute(&table.Level2, summarized)
		}
	}

	// Defense in depth: no Down route may ever be installed in the L2 RIB.
	table.Level2 = filterDown(table.Level2)
	sortRoutes(table.Level1)
	sortRoutes(table.Level2)
	return table
}

// LeakL2ToL1 converts L2 routes into L1 routes with Up/Down=1.
func LeakL2ToL1(routes []Route) []Route {
	out := make([]Route, 0, len(routes))
	for _, route := range routes {
		if route.Default || route.UpDown {
			continue
		}
		leaked := route
		leaked.Level = Level1
		leaked.SourceLevel = Level2
		leaked.UpDown = true
		out = append(out, leaked)
	}
	return out
}

// SummarizeL1ToL2 prepares L1 routes for advertisement into L2.
//
// The RFC 5302 up/down bit is the loop-prevention barrier: any route carrying
// Up/Down=1 originated in L2 and must never be sent back into L2 by another
// boundary router.
func SummarizeL1ToL2(routes []Route) []Route {
	out := make([]Route, 0, len(routes))
	for _, route := range routes {
		if route.Default || route.UpDown {
			continue
		}
		summarized := route
		summarized.Level = Level2
		if summarized.SourceLevel == 0 {
			summarized.SourceLevel = Level1
		}
		summarized.UpDown = false
		out = append(out, summarized)
	}
	return out
}

type firstHop struct {
	lsp    LSPID
	system SystemID
}

type spfState struct {
	distances map[LSPID]uint32
	firstHops map[LSPID]firstHop
	entries   map[LSPID]LSP
	roots     map[LSPID]bool
}

func computeLevelRoutes(local SystemID, db *LSDB, level Level) ([]Route, *spfState) {
	if db == nil {
		return nil, nil
	}
	entries := make(map[LSPID]LSP)
	for _, lsp := range db.Entries() {
		entries[lsp.LSPID] = lsp
	}
	if len(entries) == 0 {
		return nil, nil
	}
	state := runSPF(local, entries)
	if state == nil {
		return nil, nil
	}

	byPrefix := make(map[netip.Prefix]Route)
	for id, lsp := range entries {
		distance, reachable := state.distances[id]
		if !reachable {
			continue
		}
		hop := state.firstHops[id]
		for _, prefix := range lsp.Prefixes {
			if !prefix.Prefix.IsValid() {
				continue
			}
			// A Down route in an L2 LSDB is protocol-invalid.  Ignoring it
			// here is the final guard against re-leaking into the backbone.
			if level == Level2 && prefix.UpDown {
				continue
			}
			route := Route{
				Prefix:      prefix.Prefix.Masked(),
				Metric:      saturatingAdd(distance, prefix.Metric),
				NextHop:     hop.system,
				NextHopLSP:  hop.lsp,
				ExitLSP:     lsp.LSPID,
				Level:       level,
				SourceLevel: level,
				UpDown:      prefix.UpDown,
			}
			if state.roots[id] {
				route.NextHop = local
				route.NextHopLSP = LSPID{}
			}
			mergeRouteMap(byPrefix, route)
		}
	}
	routes := make([]Route, 0, len(byPrefix))
	for _, route := range byPrefix {
		routes = append(routes, route)
	}
	sortRoutes(routes)
	return routes, state
}

func runSPF(local SystemID, entries map[LSPID]LSP) *spfState {
	roots := make(map[LSPID]bool)
	for id := range entries {
		if id.SystemID == local && !id.IsPseudonode() {
			roots[id] = true
		}
	}
	if len(roots) == 0 {
		return nil
	}

	state := &spfState{
		distances: make(map[LSPID]uint32),
		firstHops: make(map[LSPID]firstHop),
		entries:   entries,
		roots:     roots,
	}
	pq := &distanceHeap{}
	heap.Init(pq)
	for id := range roots {
		state.distances[id] = 0
		state.firstHops[id] = firstHop{system: local}
		heap.Push(pq, distanceItem{id: id, distance: 0})
	}

	for pq.Len() > 0 {
		item := heap.Pop(pq).(distanceItem)
		if current, ok := state.distances[item.id]; !ok || current != item.distance {
			continue
		}
		lsp := entries[item.id]
		for _, adjacency := range lsp.Neighbors {
			target, ok := resolveNeighbor(entries, adjacency.LSPID)
			if !ok || target == item.id {
				continue
			}
			candidate := saturatingAdd(item.distance, adjacency.Metric)
			current, seen := state.distances[target]
			if seen && candidate > current {
				continue
			}
			if seen && candidate == current {
				// Preserve deterministic first-hop selection on equal-cost
				// paths.
				existing := state.firstHops[target]
				proposed := state.firstHops[item.id]
				if roots[item.id] {
					proposed = firstHop{lsp: target, system: entries[target].LSPID.SystemID}
				}
				if compareFirstHop(existing, proposed) <= 0 {
					continue
				}
			}

			hop := state.firstHops[item.id]
			if roots[item.id] {
				hop = firstHop{lsp: target, system: entries[target].LSPID.SystemID}
			}
			state.distances[target] = candidate
			state.firstHops[target] = hop
			heap.Push(pq, distanceItem{id: target, distance: candidate})
		}
	}
	return state
}

func resolveNeighbor(entries map[LSPID]LSP, id LSPID) (LSPID, bool) {
	if _, ok := entries[id]; ok {
		return id, true
	}
	// Adjacencies normally reference fragment zero.  Be tolerant of a peer
	// that only advertised a higher fragment.
	base := id
	base.Fragment = 0
	if _, ok := entries[base]; ok {
		return base, true
	}
	var best LSPID
	found := false
	for candidate := range entries {
		if candidate.SystemID != id.SystemID || candidate.Pseudonode != id.Pseudonode {
			continue
		}
		if !found || candidate.Compare(best) < 0 {
			best = candidate
			found = true
		}
	}
	return best, found
}

func nearestAttached(state *spfState) *Route {
	var best *Route
	for id, lsp := range state.entries {
		if !lsp.Attached {
			continue
		}
		distance, reachable := state.distances[id]
		if !reachable {
			continue
		}
		hop := state.firstHops[id]
		route := Route{
			Metric:      distance,
			NextHop:     hop.system,
			NextHopLSP:  hop.lsp,
			ExitLSP:     id,
			Level:       Level1,
			SourceLevel: Level1,
			Default:     true,
		}
		if state.roots[id] {
			route.NextHop = state.entries[id].LSPID.SystemID
			route.NextHopLSP = LSPID{}
		}
		if best == nil || betterDefault(route, *best) {
			candidate := route
			best = &candidate
		}
	}
	return best
}

func betterDefault(candidate, current Route) bool {
	if candidate.Metric != current.Metric {
		return candidate.Metric < current.Metric
	}
	return candidate.ExitLSP.Compare(current.ExitLSP) < 0
}

func bestExact(routes []Route, prefix netip.Prefix) (Route, bool) {
	var best Route
	found := false
	for _, route := range routes {
		if route.Default || route.Prefix != prefix {
			continue
		}
		if !found || betterRoute(route, best) {
			best = route
			found = true
		}
	}
	return best, found
}

func longestMatch(routes []Route, addr netip.Addr) (Route, bool) {
	var best Route
	found := false
	for _, route := range routes {
		if route.Default || !route.Prefix.Contains(addr) {
			continue
		}
		if !found || route.Prefix.Bits() > best.Prefix.Bits() ||
			(route.Prefix.Bits() == best.Prefix.Bits() && betterRoute(route, best)) {
			best = route
			found = true
		}
	}
	return best, found
}

func mergeRouteMap(routes map[netip.Prefix]Route, candidate Route) {
	current, ok := routes[candidate.Prefix]
	if !ok || betterRoute(candidate, current) {
		routes[candidate.Prefix] = candidate
	}
}

func mergeRoute(routes *[]Route, candidate Route) {
	list := *routes
	for i, current := range list {
		if current.Prefix == candidate.Prefix {
			if !betterRoute(candidate, current) {
				return
			}
			list[i] = candidate
			*routes = list
			return
		}
	}
	*routes = append(list, candidate)
}

func betterRoute(candidate, current Route) bool {
	// Both routes already belong to the same RIB/prefix.  Intra-area
	// reachability always wins over a Down-leaked path.
	if candidate.UpDown != current.UpDown {
		return !candidate.UpDown
	}
	if candidate.Metric != current.Metric {
		return candidate.Metric < current.Metric
	}
	if cmp := candidate.ExitLSP.Compare(current.ExitLSP); cmp != 0 {
		return cmp < 0
	}
	return candidate.NextHopLSP.Compare(current.NextHopLSP) < 0
}

func filterDown(routes []Route) []Route {
	out := routes[:0]
	for _, route := range routes {
		if route.UpDown {
			continue
		}
		out = append(out, route)
	}
	return out
}

func sortRoutes(routes []Route) {
	sort.Slice(routes, func(i, j int) bool {
		if routes[i].Prefix.Bits() != routes[j].Prefix.Bits() {
			return routes[i].Prefix.Bits() < routes[j].Prefix.Bits()
		}
		if cmp := routes[i].Prefix.Addr().Compare(routes[j].Prefix.Addr()); cmp != 0 {
			return cmp < 0
		}
		return betterRoute(routes[i], routes[j])
	})
}

func compareFirstHop(a, b firstHop) int {
	if cmp := a.lsp.Compare(b.lsp); cmp != 0 {
		return cmp
	}
	return a.system.Compare(b.system)
}

func saturatingAdd(a, b uint32) uint32 {
	sum := uint64(a) + uint64(b)
	if sum > uint64(^uint32(0)) {
		return ^uint32(0)
	}
	return uint32(sum)
}

type distanceItem struct {
	id       LSPID
	distance uint32
}

type distanceHeap []distanceItem

func (h distanceHeap) Len() int { return len(h) }
func (h distanceHeap) Less(i, j int) bool {
	if h[i].distance != h[j].distance {
		return h[i].distance < h[j].distance
	}
	return h[i].id.Compare(h[j].id) < 0
}
func (h distanceHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *distanceHeap) Push(value any) {
	*h = append(*h, value.(distanceItem))
}
func (h *distanceHeap) Pop() any {
	old := *h
	item := old[len(old)-1]
	*h = old[:len(old)-1]
	return item
}

// String provides a compact route representation for diagnostics and tests.
func (r Route) String() string {
	if r.Default {
		return fmt.Sprintf("default via %s metric %d", r.ExitLSP, r.Metric)
	}
	return fmt.Sprintf("%s metric %d via %s", r.Prefix, r.Metric, r.ExitLSP)
}
