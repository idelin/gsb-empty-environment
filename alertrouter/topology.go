// Package alertrouter routes data-center monitoring alerts through a resource
// dependency topology.
//
// It implements four cooperating mechanisms, using only the Go standard
// library:
//
//   - Topology based parent/child inhibition over a resource DAG.
//   - Hysteretic flapping detection (sliding window or EWMA flip rate).
//   - Label matched silences with explicit time windows.
//   - Grouped aggregation windows (group wait / group interval).
package alertrouter

import (
	"errors"
	"fmt"
	"sort"
)

// ErrCycle is returned when adding a dependency would close a directed cycle.
var ErrCycle = errors.New("alertrouter: dependency would create a cycle")

// ErrUnknownResource is returned when an alert references a resource that is
// not part of the topology.
var ErrUnknownResource = errors.New("alertrouter: unknown resource")

// Topology is a directed acyclic graph of data-center resources.
//
// An edge A -> B means that A is an upstream dependency (parent) of B.
// Typical layers are rack/switch -> host -> container/service. Alert
// inhibition follows the edge direction: a firing alert on an ancestor
// suppresses every firing alert on its transitive descendants.
type Topology struct {
	// parents maps a resource to its direct upstream dependencies.
	parents map[string]map[string]struct{}
	// children maps a resource to its direct downstream dependents.
	children map[string]map[string]struct{}
	// ancestors maps a resource to all of its transitive ancestors,
	// including itself. The transitive closure is maintained incrementally.
	ancestors map[string]map[string]struct{}
}

// NewTopology creates an empty topology.
func NewTopology() *Topology {
	return &Topology{
		parents:   make(map[string]map[string]struct{}),
		children:  make(map[string]map[string]struct{}),
		ancestors: make(map[string]map[string]struct{}),
	}
}

// AddResource registers a resource. It is a no-op when the resource already
// exists.
func (t *Topology) AddResource(id string) {
	t.ensure(id)
}

func (t *Topology) ensure(id string) {
	if _, ok := t.parents[id]; !ok {
		t.parents[id] = make(map[string]struct{})
		t.children[id] = make(map[string]struct{})
		t.ancestors[id] = map[string]struct{}{id: {}}
	}
}

// HasResource reports whether id is registered.
func (t *Topology) HasResource(id string) bool {
	_, ok := t.parents[id]
	return ok
}

// AddDependency records that parent is an upstream dependency of child.
// Both resources are created on demand. It returns ErrCycle when the edge
// would make the graph cyclic, and ErrUnknownResource-style validation is not
// needed because resources are created implicitly.
func (t *Topology) AddDependency(parent, child string) error {
	if parent == child {
		return fmt.Errorf("%w: %s -> %s", ErrCycle, parent, child)
	}
	t.ensure(parent)
	t.ensure(child)

	// The edge parent -> child closes a cycle when child (or something
	// reachable from child) is already an upstream ancestor of parent, i.e.
	// parent can already reach child through the existing graph.
	if _, reachable := t.ancestors[parent][child]; reachable {
		return fmt.Errorf("%w: %s -> %s", ErrCycle, parent, child)
	}

	if _, exists := t.parents[child][parent]; exists {
		return nil
	}
	t.parents[child][parent] = struct{}{}
	t.children[parent][child] = struct{}{}

	// Incremental transitive closure. Every descendant of child (including
	// child itself) inherits the full ancestor set of parent.
	parentAncestors := t.ancestors[parent]
	for desc := range t.ancestorsOfWithSelf(child) {
		anc := t.ancestors[desc]
		for a := range parentAncestors {
			anc[a] = struct{}{}
		}
	}
	return nil
}

// ancestorsOfWithSelf returns every resource reachable by following child
// edges starting at id, including id itself. It is only used while mutating
// the graph; the stored closure is used on the hot path.
func (t *Topology) ancestorsOfWithSelf(id string) map[string]struct{} {
	result := map[string]struct{}{id: {}}
	stack := []string{id}
	for len(stack) > 0 {
		cur := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		for c := range t.children[cur] {
			if _, seen := result[c]; !seen {
				result[c] = struct{}{}
				stack = append(stack, c)
			}
		}
	}
	return result
}

// Ancestors returns the transitive upstream resources of id, excluding id
// itself. The returned slice is sorted and safe to keep.
func (t *Topology) Ancestors(id string) []string {
	set, ok := t.ancestors[id]
	if !ok {
		return nil
	}
	out := make([]string, 0, len(set))
	for a := range set {
		if a != id {
			out = append(out, a)
		}
	}
	sort.Strings(out)
	return out
}

// Descendants returns the transitive downstream resources of id, excluding id
// itself. The returned slice is sorted and safe to keep.
func (t *Topology) Descendants(id string) []string {
	if _, ok := t.children[id]; !ok {
		return nil
	}
	seen := map[string]struct{}{}
	stack := []string{id}
	for len(stack) > 0 {
		cur := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		for c := range t.children[cur] {
			if _, ok := seen[c]; !ok {
				seen[c] = struct{}{}
				stack = append(stack, c)
			}
		}
	}
	out := make([]string, 0, len(seen))
	for r := range seen {
		out = append(out, r)
	}
	sort.Strings(out)
	return out
}

// Resources returns every registered resource id in sorted order.
func (t *Topology) Resources() []string {
	out := make([]string, 0, len(t.parents))
	for id := range t.parents {
		out = append(out, id)
	}
	sort.Strings(out)
	return out
}

// Validate reports ErrCycle if the stored graph is not acyclic. The closure
// invariant prevents cycles being created, so this mainly supports callers
// that want an explicit sanity check.
func (t *Topology) Validate() error {
	const (
		white = 0
		gray  = 1
		black = 2
	)
	color := make(map[string]int, len(t.parents))
	var visit func(id string) error
	visit = func(id string) error {
		if color[id] == gray {
			return fmt.Errorf("%w at %s", ErrCycle, id)
		}
		if color[id] == black {
			return nil
		}
		color[id] = gray
		// Deterministic traversal order.
		kids := make([]string, 0, len(t.children[id]))
		for c := range t.children[id] {
			kids = append(kids, c)
		}
		sort.Strings(kids)
		for _, c := range kids {
			if err := visit(c); err != nil {
				return err
			}
		}
		color[id] = black
		return nil
	}
	for id := range t.parents {
		if err := visit(id); err != nil {
			return err
		}
	}
	return nil
}
