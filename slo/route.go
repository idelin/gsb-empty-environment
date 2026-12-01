package slo

import (
	"sort"
	"strings"
	"sync"
)

// RouteGroup is an aggregated batch of notifiable alerts sharing the same
// receiver and group-by label values.
type RouteGroup struct {
	// Receiver is the matched route receiver name.
	Receiver string
	// GroupKey uniquely identifies the group within a routing result.
	GroupKey string
	// Labels are the group-by label values.
	Labels map[string]string
	// Alerts are the aggregated alerts in deterministic fingerprint order.
	Alerts []*Alert
	// Count is len(Alerts).
	Count int
	// MaxSeverity is the highest severity among the group alerts.
	MaxSeverity Severity
	// Fingerprint is the stable group identity (same as GroupKey).
	Fingerprint string
}

// AlertNames returns the alert names in the group.
func (g *RouteGroup) AlertNames() []string {
	names := make([]string, 0, len(g.Alerts))
	for _, alert := range g.Alerts {
		names = append(names, alert.AlertName)
	}
	return names
}

// Route is a routing node: alerts whose labels match all Matchers are
// dispatched to Receiver and aggregated by GroupBy labels. Children are
// tried first (first matching branch wins), mirroring a small routing
// tree.
type Route struct {
	Receiver string
	Matchers []Matcher
	GroupBy  []string
	Children []*Route
}

// NewRoute builds a route node.
func NewRoute(receiver string, matchers []Matcher, groupBy []string, children ...*Route) *Route {
	return &Route{
		Receiver: receiver,
		Matchers: matchers,
		GroupBy:  append([]string(nil), groupBy...),
		Children: children,
	}
}

// Router matches alerts against an ordered route tree and aggregates the
// eligible alerts into RouteGroups.
type Router struct {
	routes []*Route
}

// NewRouter creates a Router from top-level routes in priority order.
func NewRouter(routes ...*Route) *Router {
	return &Router{routes: routes}
}

// DefaultRouter groups all alerts by service and sends them to the
// "default" receiver.
func DefaultRouter() *Router {
	return NewRouter(NewRoute("default", nil, []string{"service"}))
}

// routeFor returns the deepest matching route for alert. The first
// top-level route whose matchers match is selected; its children are
// walked in order and the first matching child branch wins. If no route
// matches, the default route is returned.
func (r *Router) routeFor(alert *Alert) *Route {
	var walk func(routes []*Route) *Route
	walk = func(routes []*Route) *Route {
		for _, route := range routes {
			if !MatchAll(route.Matchers, alert.Labels) {
				continue
			}
			if child := walk(route.Children); child != nil {
				return child
			}
			return route
		}
		return nil
	}
	if route := walk(r.routes); route != nil {
		return route
	}
	return NewRoute("default", nil, []string{"service"})
}

// Route aggregates the given (already disposition-filtered) alerts into
// groups. Groups and their alerts are sorted deterministically.
func (r *Router) Route(alerts []*Alert) []*RouteGroup {
	groupsByKey := make(map[string]*RouteGroup)
	var order []string

	for _, alert := range alerts {
		route := r.routeFor(alert)
		labels := make(map[string]string, len(route.GroupBy))
		parts := make([]string, 0, len(route.GroupBy)+1)
		for _, key := range route.GroupBy {
			value := alert.Labels[key]
			labels[key] = value
			parts = append(parts, key+"="+value)
		}
		groupKey := route.Receiver + "|" + strings.Join(parts, ",")
		group := groupsByKey[groupKey]
		if group == nil {
			group = &RouteGroup{
				Receiver:    route.Receiver,
				GroupKey:    groupKey,
				Fingerprint: groupKey,
				Labels:      labels,
			}
			groupsByKey[groupKey] = group
			order = append(order, groupKey)
		}
		group.Alerts = append(group.Alerts, alert)
	}

	groups := make([]*RouteGroup, 0, len(order))
	for _, key := range order {
		group := groupsByKey[key]
		sort.Slice(group.Alerts, func(i, j int) bool {
			return group.Alerts[i].Fingerprint < group.Alerts[j].Fingerprint
		})
		group.Count = len(group.Alerts)
		for _, alert := range group.Alerts {
			if alert.Severity > group.MaxSeverity {
				group.MaxSeverity = alert.Severity
			}
		}
		groups = append(groups, group)
	}
	sort.Slice(groups, func(i, j int) bool {
		return groups[i].GroupKey < groups[j].GroupKey
	})
	return groups
}

// Notifier receives routed groups. It is the integration point for
// actual notification delivery; the package only models dispatch.
type Notifier interface {
	Notify(groups []*RouteGroup)
}

// NotifierFunc adapts a function to a Notifier.
type NotifierFunc func(groups []*RouteGroup)

// Notify calls the wrapped function.
func (f NotifierFunc) Notify(groups []*RouteGroup) { f(groups) }

// MemoryNotifier records every dispatched batch for test assertions.
type MemoryNotifier struct {
	mu      sync.Mutex
	Batches [][]*RouteGroup
}

// Notify appends a defensive copy of the batch.
func (n *MemoryNotifier) Notify(groups []*RouteGroup) {
	n.mu.Lock()
	defer n.mu.Unlock()
	batch := make([]*RouteGroup, len(groups))
	copy(batch, groups)
	n.Batches = append(n.Batches, batch)
}

// Snapshot returns copies of all recorded batches.
func (n *MemoryNotifier) Snapshot() [][]*RouteGroup {
	n.mu.Lock()
	defer n.mu.Unlock()
	out := make([][]*RouteGroup, len(n.Batches))
	for i, batch := range n.Batches {
		out[i] = append([]*RouteGroup(nil), batch...)
	}
	return out
}

// Last returns the most recent batch, or nil.
func (n *MemoryNotifier) Last() []*RouteGroup {
	n.mu.Lock()
	defer n.mu.Unlock()
	if len(n.Batches) == 0 {
		return nil
	}
	return append([]*RouteGroup(nil), n.Batches[len(n.Batches)-1]...)
}
