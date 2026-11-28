package flowspec

import (
	"net/netip"
	"sync"
)

// UniRoute is one best unicast route held in the local RIB for a prefix.
type UniRoute struct {
	Prefix   netip.Prefix
	OriginAS uint32
	// Nexthop and Neighbour identify the announcing peer; they are retained
	// for diagnostics and do not affect RFC 8955 §6 AS comparison.
	Nexthop   netip.Addr
	Neighbour string
}

// trieNode is a binary radix node keyed by individual address bits.
type trieNode struct {
	children [2]*trieNode
	route    *UniRoute // non-nil only when a prefix terminates here
}

// addrTrie stores routes of one address family.
type addrTrie struct {
	root    *trieNode
	bits    int
	version uint64
}

func newAddrTrie(bits int) *addrTrie {
	return &addrTrie{root: &trieNode{}, bits: bits}
}

// RIB is the local unicast RIB supporting the RFC 8955 §6 lookup procedure.
// It is safe for concurrent use.
type RIB struct {
	mu      sync.RWMutex
	v4      *addrTrie
	v6      *addrTrie
	version uint64
}

// NewRIB creates an empty unicast RIB.
func NewRIB() *RIB {
	return &RIB{
		v4: newAddrTrie(32),
		v6: newAddrTrie(128),
	}
}

func (r *RIB) trieFor(afi uint8) (*addrTrie, bool) {
	switch afi {
	case AFIIPv4:
		return r.v4, true
	case AFIIPv6:
		return r.v6, true
	default:
		return nil, false
	}
}

// Add installs or replaces the best route for the given prefix and bumps the
// RIB version so that dependent Flow Spec rules can be revalidated.
func (r *RIB) Add(route UniRoute) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	t, ok := r.trieFor(afiOf(route.Prefix.Addr()))
	if !ok {
		return errUnknownAFI
	}
	node := t.walkTo(route.Prefix, true)
	changed := node.route == nil || node.route.OriginAS != route.OriginAS
	cp := route
	node.route = &cp
	if changed {
		t.version++
		r.version++
	}
	return nil
}

// Delete removes the route for an exact prefix. It reports whether a route was
// present and bumps the version when something changed.
func (r *RIB) Delete(prefix netip.Prefix) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	t, ok := r.trieFor(afiOf(prefix.Addr()))
	if !ok {
		return false
	}
	node := t.walkTo(prefix, false)
	if node == nil || node.route == nil {
		return false
	}
	node.route = nil
	t.version++
	r.version++
	return true
}

// LPM returns the longest-prefix route covering addr, if any.
func (r *RIB) LPM(addr netip.Addr) (UniRoute, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	t, ok := r.trieFor(afiOf(addr))
	if !ok {
		return UniRoute{}, false
	}
	bits := addr.AsSlice()
	node := t.root
	var best *UniRoute
	if node.route != nil {
		best = node.route
	}
	for i := 0; i < t.bits; i++ {
		node = node.children[bitAt(bits, i)]
		if node == nil {
			break
		}
		if node.route != nil {
			best = node.route
		}
	}
	if best == nil {
		return UniRoute{}, false
	}
	return *best, true
}

// Exact returns the route installed at prefix itself, without considering
// shorter covering prefixes.
func (r *RIB) Exact(prefix netip.Prefix) (UniRoute, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	t, ok := r.trieFor(afiOf(prefix.Addr()))
	if !ok {
		return UniRoute{}, false
	}
	node := t.walkTo(prefix, false)
	if node == nil || node.route == nil {
		return UniRoute{}, false
	}
	return *node.route, true
}

// MoreSpecific returns the best routes of every prefix strictly more specific
// than prefix that is present in the RIB.
func (r *RIB) MoreSpecific(prefix netip.Prefix) []UniRoute {
	r.mu.RLock()
	defer r.mu.RUnlock()
	t, ok := r.trieFor(afiOf(prefix.Addr()))
	if !ok {
		return nil
	}
	node := t.walkTo(prefix, false)
	if node == nil {
		return nil
	}
	var routes []UniRoute
	// Start from the two strict children so the prefix itself is excluded.
	collectRoutes(node.children[0], &routes)
	collectRoutes(node.children[1], &routes)
	return routes
}

// Version returns the monotonically increasing RIB revision. It changes on
// every add/delete that alters installed state.
func (r *RIB) Version() uint64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.version
}

func (t *addrTrie) walkTo(prefix netip.Prefix, create bool) *trieNode {
	bits := prefix.Masked().Addr().AsSlice()
	node := t.root
	for i := 0; i < prefix.Bits(); i++ {
		idx := bitAt(bits, i)
		if node.children[idx] == nil {
			if !create {
				return nil
			}
			node.children[idx] = &trieNode{}
		}
		node = node.children[idx]
	}
	return node
}

// collectRoutes gathers all terminating routes in the subtree rooted at node.
func collectRoutes(node *trieNode, out *[]UniRoute) {
	if node == nil {
		return
	}
	if node.route != nil {
		*out = append(*out, *node.route)
	}
	collectRoutes(node.children[0], out)
	collectRoutes(node.children[1], out)
}

func afiOf(addr netip.Addr) uint8 {
	if addr.Is6() {
		return AFIIPv6
	}
	return AFIIPv4
}
