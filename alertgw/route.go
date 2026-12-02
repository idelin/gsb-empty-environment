package alertgw

import (
	"strings"
	"time"
)

// Package defaults applied when no ancestor route configures a value.
var (
	DefaultGroupBy        = []string{"alertname"}
	DefaultGroupWait      = 30 * time.Second
	DefaultGroupInterval  = 5 * time.Minute
	DefaultRepeatInterval = time.Hour
)

// TimingConfig holds the three notification windows of a route. Zero
// values mean "inherit from the nearest ancestor"; resolution finally
// falls back to the package defaults.
type TimingConfig struct {
	GroupWait      time.Duration
	GroupInterval  time.Duration
	RepeatInterval time.Duration
}

// Route is a node of the depth-first routing tree. Matchers decide whether
// the branch applies; Children are evaluated in order.
type Route struct {
	// Name is an optional human-readable identifier used in traces.
	Name string
	// Receiver is the notification receiver the matched route targets.
	Receiver string
	// Matchers are AND-combined. An empty list matches every alert.
	Matchers []Matcher
	// Continue controls sibling penetration: false stops after the first
	// matching branch at this level; true keeps evaluating later siblings.
	Continue bool
	// GroupBy lists the labels whose values form the group key. A nil
	// slice inherits the ancestor value; an empty non-nil slice groups all
	// alerts of the receiver into a single group.
	GroupBy []string
	// Timing windows; zero fields inherit from ancestors/defaults.
	Timing TimingConfig
	// MuteIntervals active for this route. A nil slice inherits the
	// nearest ancestor list; a non-nil (possibly empty) slice overrides.
	MuteIntervals []MuteInterval
	// Children are the nested routes evaluated depth-first.
	Children []*Route

	parent *Route
}

// AddChild appends child to r and binds its parent pointer. It returns r
// to allow fluent tree construction.
func (r *Route) AddChild(child *Route) *Route {
	child.parent = r
	r.Children = append(r.Children, child)
	return r
}

// BindParents wires parent pointers for a tree built with struct literals.
// NewDispatcher calls it automatically; it is idempotent.
func (r *Route) BindParents() {
	bindParents(r, nil)
}

func bindParents(r, parent *Route) {
	r.parent = parent
	for _, child := range r.Children {
		bindParents(child, r)
	}
}

// Path returns the slash-joined chain of route names from the root to r.
// Unnamed nodes are rendered as "?".
func (r *Route) Path() string {
	var parts []string
	for cur := r; cur != nil; cur = cur.parent {
		name := cur.Name
		if name == "" {
			name = "?"
		}
		parts = append(parts, name)
	}
	for i, j := 0, len(parts)-1; i < j; i, j = i+1, j-1 {
		parts[i], parts[j] = parts[j], parts[i]
	}
	return "/" + strings.Join(parts, "/")
}

// EffectiveConfig is the resolved configuration of a route after applying
// ancestor inheritance and package defaults.
type EffectiveConfig struct {
	Route          *Route
	Path           string
	Receiver       string
	GroupBy        []string
	GroupWait      time.Duration
	GroupInterval  time.Duration
	RepeatInterval time.Duration
	MuteIntervals  []MuteInterval
}

// Effective resolves inherited group_by, timing and mute configuration by
// walking from the root down to the route; explicit child values win.
func (r *Route) Effective() EffectiveConfig {
	chain := make([]*Route, 0, 8)
	for cur := r; cur != nil; cur = cur.parent {
		chain = append(chain, cur)
	}

	groupBy := DefaultGroupBy
	groupWait := DefaultGroupWait
	groupInterval := DefaultGroupInterval
	repeatInterval := DefaultRepeatInterval
	mutes := []MuteInterval(nil)
	receiver := ""

	for i := len(chain) - 1; i >= 0; i-- {
		cur := chain[i]
		if cur.Receiver != "" {
			receiver = cur.Receiver
		}
		if cur.GroupBy != nil {
			groupBy = cur.GroupBy
		}
		if cur.Timing.GroupWait > 0 {
			groupWait = cur.Timing.GroupWait
		}
		if cur.Timing.GroupInterval > 0 {
			groupInterval = cur.Timing.GroupInterval
		}
		if cur.Timing.RepeatInterval > 0 {
			repeatInterval = cur.Timing.RepeatInterval
		}
		if cur.MuteIntervals != nil {
			mutes = cur.MuteIntervals
		}
	}

	return EffectiveConfig{
		Route:          r,
		Path:           r.Path(),
		Receiver:       receiver,
		GroupBy:        groupBy,
		GroupWait:      groupWait,
		GroupInterval:  groupInterval,
		RepeatInterval: repeatInterval,
		MuteIntervals:  mutes,
	}
}

// GroupKey computes the aggregation key for a label set from the resolved
// group_by labels. An empty group_by yields the constant key "".
func GroupKey(groupBy []string, labels LabelSet) string {
	if len(groupBy) == 0 {
		return ""
	}
	parts := make([]string, 0, len(groupBy))
	for _, name := range groupBy {
		parts = append(parts, name+"="+labels[name])
	}
	return strings.Join(parts, ",")
}

// Match returns the terminal routes that receive an alert with the given
// labels, in depth-first traversal order. The traversal implements the
// continue semantics described on Route.
func (r *Route) Match(labels LabelSet) []*Route {
	var matches []*Route
	r.matchInto(labels, &matches)
	return matches
}

func (r *Route) matchInto(labels LabelSet, out *[]*Route) {
	if !MatchAll(r.Matchers, labels) {
		return
	}
	if len(r.Children) == 0 {
		*out = append(*out, r)
		return
	}

	branchMatched := false
	for _, child := range r.Children {
		before := len(*out)
		child.matchInto(labels, out)
		if len(*out) > before {
			branchMatched = true
			// The child branch produced a match; its Continue flag decides
			// whether later siblings at this level are evaluated.
			if !child.Continue {
				break
			}
		}
	}
	if !branchMatched {
		// No descendant branch matched: this route itself is the target.
		*out = append(*out, r)
	}
}
