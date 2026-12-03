package grllgr

import (
	"net/netip"
	"sync"
)

// RIB is an in-memory Adj-RIB-In keyed by prefix and peer.
type RIB struct {
	mu     sync.RWMutex
	routes map[RouteKey]*Route
}

// NewRIB creates an empty RIB.
func NewRIB() *RIB {
	return &RIB{routes: make(map[RouteKey]*Route)}
}

// Upsert inserts or replaces the route. The stored value is a deep copy.
func (r *RIB) Upsert(route Route) Route {
	key := route.Key()
	stored := route.Clone()
	r.mu.Lock()
	r.routes[key] = &stored
	r.mu.Unlock()
	return stored.Clone()
}

// Get returns a deep copy of the route for key.
func (r *RIB) Get(key RouteKey) (Route, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	route, ok := r.routes[key]
	if !ok {
		return Route{}, false
	}
	return route.Clone(), true
}

// Remove deletes key and returns the removed route copy.
func (r *RIB) Remove(key RouteKey) (Route, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	route, ok := r.routes[key]
	if !ok {
		return Route{}, false
	}
	removed := route.Clone()
	delete(r.routes, key)
	return removed, true
}

// Mutate applies fn to the stored route and returns a copy.
func (r *RIB) Mutate(key RouteKey, fn func(*Route)) (Route, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	route, ok := r.routes[key]
	if !ok {
		return Route{}, false
	}
	if fn != nil {
		fn(route)
	}
	return route.Clone(), true
}

// Len returns the number of stored adjacency routes.
func (r *RIB) Len() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.routes)
}

// Routes returns deep copies of all routes.
func (r *RIB) Routes() []Route {
	r.mu.RLock()
	routes := make([]Route, 0, len(r.routes))
	for _, route := range r.routes {
		routes = append(routes, route.Clone())
	}
	r.mu.RUnlock()
	return routes
}

// RoutesForPeer returns all routes learned from peerID.
func (r *RIB) RoutesForPeer(peerID string) []Route {
	routes := r.Routes()
	filtered := make([]Route, 0)
	for _, route := range routes {
		if route.Path.PeerID == peerID {
			filtered = append(filtered, route)
		}
	}
	return filtered
}

// ForPrefix returns all routes for prefix.
func (r *RIB) ForPrefix(prefix netip.Prefix) []Route {
	routes := r.Routes()
	filtered := make([]Route, 0)
	for _, route := range routes {
		if route.Path.Prefix == prefix {
			filtered = append(filtered, route)
		}
	}
	return filtered
}

// Best returns the preferred route for prefix using CompareRoutes.
func (r *RIB) Best(prefix netip.Prefix) (Route, bool) {
	return SelectBestRoutes(r.ForPrefix(prefix))
}

// BestByPrefix returns one best route for every stored prefix.
func (r *RIB) BestByPrefix() map[netip.Prefix]Route {
	routes := r.Routes()
	best := make(map[netip.Prefix]Route)
	for _, route := range routes {
		prefix := route.Path.Prefix
		current, ok := best[prefix]
		if !ok || CompareRoutes(route, current) < 0 {
			best[prefix] = route.Clone()
		}
	}
	return best
}
