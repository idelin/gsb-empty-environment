package rsvpte

import (
	"fmt"
	"sort"
)

// Link is a directed TE link. A bidirectional link is normally represented by
// two Link values with opposite From/To endpoints and separate LinkIDs.
type Link struct {
	ID         LinkID
	From       NodeID
	To         NodeID
	Capacity   Bandwidth
	IGPMetric  float64
	TEMetric   float64
	AdminGroup AdminGroup
	SRLG       []SRLGID

	// Down marks the link administratively unavailable. The zero value is up.
	Down bool
}

func (l Link) metric(t MetricType) float64 {
	if t == MetricTE && l.TEMetric > 0 {
		return l.TEMetric
	}
	return l.IGPMetric
}

func (l Link) validate() error {
	if l.ID == "" {
		return fmt.Errorf("%w: empty link id", ErrInvalidLink)
	}
	if l.From == "" || l.To == "" {
		return fmt.Errorf("%w: link %q has an empty endpoint", ErrInvalidLink, l.ID)
	}
	if l.From == l.To {
		return fmt.Errorf("%w: link %q is a self loop", ErrInvalidLink, l.ID)
	}
	if !l.Capacity.Valid() || l.Capacity <= 0 {
		return fmt.Errorf("%w: link %q capacity must be positive", ErrInvalidLink, l.ID)
	}
	if !finite(l.IGPMetric) || !finite(l.TEMetric) || l.IGPMetric < 0 || l.TEMetric < 0 {
		return fmt.Errorf("%w: link %q has an invalid metric", ErrInvalidLink, l.ID)
	}
	return nil
}

func (l Link) clone() Link {
	l.SRLG = append([]SRLGID(nil), l.SRLG...)
	return l
}

// Topology is a mutable graph builder used to seed an Engine. Links are
// directed. Add both directions explicitly for bidirectional connectivity.
type Topology struct {
	nodes map[NodeID]struct{}
	links map[LinkID]Link
	out   map[NodeID][]LinkID
}

// NewTopology returns an empty topology.
func NewTopology() *Topology {
	return &Topology{
		nodes: make(map[NodeID]struct{}),
		links: make(map[LinkID]Link),
		out:   make(map[NodeID][]LinkID),
	}
}

// AddNode adds an isolated node. Adding an existing node is a no-op.
func (t *Topology) AddNode(id NodeID) {
	t.init()
	t.nodes[id] = struct{}{}
}

// AddLink validates and adds a directed link.
func (t *Topology) AddLink(l Link) error {
	t.init()
	if err := l.validate(); err != nil {
		return err
	}
	if _, ok := t.links[l.ID]; ok {
		return fmt.Errorf("%w: %q", ErrDuplicateLink, l.ID)
	}
	l = l.clone()
	t.nodes[l.From] = struct{}{}
	t.nodes[l.To] = struct{}{}
	t.links[l.ID] = l
	t.out[l.From] = append(t.out[l.From], l.ID)
	sort.Slice(t.out[l.From], func(i, j int) bool {
		return t.out[l.From][i] < t.out[l.From][j]
	})
	return nil
}

func (t *Topology) init() {
	if t.nodes == nil {
		t.nodes = make(map[NodeID]struct{})
	}
	if t.links == nil {
		t.links = make(map[LinkID]Link)
	}
	if t.out == nil {
		t.out = make(map[NodeID][]LinkID)
	}
}

// Nodes returns the node IDs in ascending order.
func (t *Topology) Nodes() []NodeID {
	out := make([]NodeID, 0, len(t.nodes))
	for id := range t.nodes {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Links returns copies of all links in ascending LinkID order.
func (t *Topology) Links() []Link {
	out := make([]Link, 0, len(t.links))
	for _, l := range t.links {
		out = append(out, l.clone())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Link returns a copy of a link.
func (t *Topology) Link(id LinkID) (Link, bool) {
	l, ok := t.links[id]
	if !ok {
		return Link{}, false
	}
	return l.clone(), true
}
