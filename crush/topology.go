// Package crush implements deterministic CRUSH placement with the straw2
// bucket algorithm.
//
// The package is self-contained and intentionally has no dependencies outside
// the Go standard library.  Topologies are built as a forest of root, rack,
// host and OSD nodes.  Bucket weights are maintained automatically from their
// children, while leaf weights remain the source of truth.
package crush

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"sync"
)

const (
	// ItemNone is the CRUSH sentinel for a shard that could not be placed.
	ItemNone = -1

	// WeightScale is the denominator used by the CRUSH 16.16 fixed-point
	// weight representation.
	WeightScale uint32 = 1 << 16
)

// NodeType is a topology level name such as "root", "rack", "host" or "osd".
type NodeType string

const (
	TypeRoot NodeType = "root"
	TypeRack NodeType = "rack"
	TypeHost NodeType = "host"
	TypeOSD  NodeType = "osd"
)

var (
	ErrNotFound       = errors.New("crush: item not found")
	ErrDuplicateID    = errors.New("crush: duplicate item id")
	ErrInvalidID      = errors.New("crush: item id must not be -1")
	ErrInvalidWeight  = errors.New("crush: invalid weight")
	ErrInvalidNode    = errors.New("crush: invalid topology node")
	ErrBucketWeight   = errors.New("crush: weights can only be set on leaf devices")
	ErrCannotRemove   = errors.New("crush: cannot remove topology root")
	ErrInsufficient   = errors.New("crush: insufficient eligible items")
	ErrInvalidRule    = errors.New("crush: invalid rule")
	ErrInvalidRetries = errors.New("crush: invalid retry policy")
)

// FixedWeight converts a floating point device weight to the 16.16 fixed-point
// representation used by CRUSH.
func FixedWeight(weight float64) (uint32, error) {
	if math.IsNaN(weight) || math.IsInf(weight, 0) || weight < 0 {
		return 0, ErrInvalidWeight
	}
	scaled := math.Round(weight * float64(WeightScale))
	if scaled > float64(^uint32(0)) {
		return 0, ErrInvalidWeight
	}
	return uint32(scaled), nil
}

// WeightAsFloat converts a 16.16 fixed-point weight to float64.
func WeightAsFloat(weight uint32) float64 {
	return float64(weight) / float64(WeightScale)
}

// Node is one item in a CRUSH topology.  ID is cluster-wide unique and is the
// value returned by placement operations.  The fields that affect placement
// are private so every mutation can update ancestor weights atomically.
type Node struct {
	ID   int
	Name string
	Type NodeType

	parent   *Node
	children []*Node
	weight   uint32 // configured weight; meaningful for leaves
	stable   uint32 // last non-zero configured weight, used for indep slot stability
	out      bool
	total    uint64 // effective weight of this node and its subtree
}

// Parent returns the parent node, or nil for a root.
func (n *Node) Parent() *Node {
	if n == nil {
		return nil
	}
	return n.parent
}

// Children returns a copy of the direct children in insertion order.
func (n *Node) Children() []*Node {
	if n == nil {
		return nil
	}
	out := make([]*Node, len(n.children))
	copy(out, n.children)
	return out
}

// IsLeaf reports whether the node is an OSD device.
func (n *Node) IsLeaf() bool {
	return n != nil && n.Type == TypeOSD
}

// Weight returns the effective 16.16 fixed-point weight.  For a bucket this is
// the sum of all eligible descendants.  An out node has effective weight 0.
func (n *Node) Weight() uint64 {
	if n == nil || n.out {
		return 0
	}
	return n.total
}

// WeightFloat returns Weight as a floating point value.
func (n *Node) WeightFloat() float64 {
	return float64(n.Weight()) / float64(WeightScale)
}

// DeclaredWeight returns the configured weight of a leaf.  Buckets have a
// declared weight of zero because their effective weight is derived.
func (n *Node) DeclaredWeight() uint32 {
	if n == nil {
		return 0
	}
	return n.weight
}

// Out reports whether the item or bucket has been administratively marked out.
func (n *Node) Out() bool {
	return n != nil && n.out
}

// In reports whether the item or bucket is administratively in.
func (n *Node) In() bool {
	return n != nil && !n.out
}

// Ancestor returns the closest ancestor (including n itself) with the given
// type.  It returns nil if no such ancestor exists.
func (n *Node) Ancestor(typ NodeType) *Node {
	for cur := n; cur != nil; cur = cur.parent {
		if cur.Type == typ {
			return cur
		}
	}
	return nil
}

// RetryPolicy controls how often the rule engine redraws a straw2 candidate.
// LocalTries bounds consecutive collision retries before the engine switches
// to a wider redraw stride; TotalTries is the hard attempt limit per slot.
type RetryPolicy struct {
	LocalTries int
	TotalTries int
}

// DefaultRetryPolicy is deliberately generous enough for large topologies
// while still bounding malformed rules and exhaustively unavailable domains.
func DefaultRetryPolicy() RetryPolicy {
	return RetryPolicy{LocalTries: 3, TotalTries: 50}
}

// Cluster owns a CRUSH topology.  A cluster may contain more than one root for
// independent pools; the first added root is used by the convenience methods.
type Cluster struct {
	mu    sync.RWMutex
	nodes map[int]*Node
	roots []*Node
	retry RetryPolicy
}

// NewCluster creates an empty topology with the default retry policy.
func NewCluster() *Cluster {
	return &Cluster{
		nodes: make(map[int]*Node),
		retry: DefaultRetryPolicy(),
	}
}

// New is an alias for NewCluster.
func New() *Cluster { return NewCluster() }

// SetRetryPolicy changes retry limits for subsequent placements.
func (c *Cluster) SetRetryPolicy(policy RetryPolicy) error {
	if policy.LocalTries < 0 || policy.TotalTries < 1 {
		return ErrInvalidRetries
	}
	c.mu.Lock()
	c.retry = policy
	c.mu.Unlock()
	return nil
}

// RetryPolicy returns the current retry policy.
func (c *Cluster) RetryPolicy() RetryPolicy {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.retry
}

// AddRoot adds a root bucket.
func (c *Cluster) AddRoot(id int, name string) (*Node, error) {
	if err := validateID(id); err != nil {
		return nil, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if _, exists := c.nodes[id]; exists {
		return nil, fmt.Errorf("%w: %d", ErrDuplicateID, id)
	}
	n := &Node{ID: id, Name: name, Type: TypeRoot}
	c.nodes[id] = n
	c.roots = append(c.roots, n)
	c.recomputeLocked(n)
	return n, nil
}

// AddRack adds a rack below an existing bucket.
func (c *Cluster) AddRack(parentID, id int, name string) (*Node, error) {
	return c.AddBucket(parentID, id, name, TypeRack)
}

// AddHost adds a host below an existing bucket.
func (c *Cluster) AddHost(parentID, id int, name string) (*Node, error) {
	return c.AddBucket(parentID, id, name, TypeHost)
}

// AddBucket adds a non-root bucket below parentID.  The type must be non-empty
// and other than "root"; OSDs are added with AddOSD so they carry a weight.
func (c *Cluster) AddBucket(parentID, id int, name string, typ NodeType) (*Node, error) {
	if err := validateID(id); err != nil {
		return nil, err
	}
	if typ == "" || typ == TypeRoot {
		return nil, ErrInvalidNode
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	parent, ok := c.nodes[parentID]
	if !ok {
		return nil, fmt.Errorf("%w: parent %d", ErrNotFound, parentID)
	}
	if parent.IsLeaf() {
		return nil, fmt.Errorf("%w: parent %d is a leaf", ErrInvalidNode, parentID)
	}
	if _, exists := c.nodes[id]; exists {
		return nil, fmt.Errorf("%w: %d", ErrDuplicateID, id)
	}
	n := &Node{ID: id, Name: name, Type: typ, parent: parent}
	parent.children = append(parent.children, n)
	c.nodes[id] = n
	c.recomputeLocked(n)
	return n, nil
}

// AddOSD adds an OSD leaf with a floating point weight.  The weight is rounded
// to 1/65536.  A zero weight is allowed; the OSD remains in the topology but is
// never selected.
func (c *Cluster) AddOSD(parentID, id int, name string, weight float64) (*Node, error) {
	fixed, err := FixedWeight(weight)
	if err != nil {
		return nil, err
	}
	return c.AddOSDFixed(parentID, id, name, fixed)
}

// AddOSDFixed adds an OSD leaf with an already converted 16.16 weight.
func (c *Cluster) AddOSDFixed(parentID, id int, name string, weight uint32) (*Node, error) {
	if err := validateID(id); err != nil {
		return nil, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	parent, ok := c.nodes[parentID]
	if !ok {
		return nil, fmt.Errorf("%w: parent %d", ErrNotFound, parentID)
	}
	if parent.IsLeaf() {
		return nil, fmt.Errorf("%w: parent %d is a leaf", ErrInvalidNode, parentID)
	}
	if _, exists := c.nodes[id]; exists {
		return nil, fmt.Errorf("%w: %d", ErrDuplicateID, id)
	}
	n := &Node{
		ID:     id,
		Name:   name,
		Type:   TypeOSD,
		parent: parent,
		weight: weight,
		stable: weight,
	}
	parent.children = append(parent.children, n)
	c.nodes[id] = n
	c.recomputeLocked(n)
	return n, nil
}

// Node returns a topology node by ID.
func (c *Cluster) Node(id int) (*Node, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	n, ok := c.nodes[id]
	return n, ok
}

// Roots returns a copy of the root list in insertion order.
func (c *Cluster) Roots() []*Node {
	c.mu.RLock()
	defer c.mu.RUnlock()
	out := make([]*Node, len(c.roots))
	copy(out, c.roots)
	return out
}

// Root returns the first root, if any.
func (c *Cluster) Root() (*Node, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	if len(c.roots) == 0 {
		return nil, false
	}
	return c.roots[0], true
}

// Len returns the number of nodes in the topology.
func (c *Cluster) Len() int {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.nodes)
}

// SetWeight updates a leaf device weight.  Updating a bucket directly would
// make its derived weight ambiguous, so this method rejects non-leaf nodes.
func (c *Cluster) SetWeight(id int, weight float64) error {
	fixed, err := FixedWeight(weight)
	if err != nil {
		return err
	}
	return c.SetWeightFixed(id, fixed)
}

// SetOSDWeight is an alias for SetWeight.
func (c *Cluster) SetOSDWeight(id int, weight float64) error {
	return c.SetWeight(id, weight)
}

// SetWeightFixed updates a leaf device weight using a 16.16 fixed value.
func (c *Cluster) SetWeightFixed(id int, weight uint32) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	n, ok := c.nodes[id]
	if !ok {
		return fmt.Errorf("%w: %d", ErrNotFound, id)
	}
	if !n.IsLeaf() {
		return fmt.Errorf("%w: %d", ErrBucketWeight, id)
	}
	n.weight = weight
	if weight > 0 {
		n.stable = weight
	}
	c.recomputeLocked(n)
	return nil
}

// SetOut marks an item or a whole bucket out/in.  Descendant leaf weights are
// retained, so setting a bucket in restores its previously configured leaves.
func (c *Cluster) SetOut(id int, out bool) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	n, ok := c.nodes[id]
	if !ok {
		return fmt.Errorf("%w: %d", ErrNotFound, id)
	}
	if n.out == out {
		return nil
	}
	n.out = out
	c.recomputeLocked(n)
	return nil
}

// SetOSDOut is an alias for SetOut.
func (c *Cluster) SetOSDOut(id int, out bool) error {
	return c.SetOut(id, out)
}

// Remove removes a node and, for a bucket, its whole descendant subtree.  The
// removed item IDs are returned in ascending order.  Roots cannot be removed.
func (c *Cluster) Remove(id int) ([]int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	n, ok := c.nodes[id]
	if !ok {
		return nil, fmt.Errorf("%w: %d", ErrNotFound, id)
	}
	if n.parent == nil {
		return nil, ErrCannotRemove
	}

	removed := make([]int, 0)
	var collect func(*Node)
	collect = func(cur *Node) {
		removed = append(removed, cur.ID)
		for _, child := range cur.children {
			collect(child)
		}
	}
	collect(n)

	parent := n.parent
	for i, child := range parent.children {
		if child == n {
			parent.children = append(parent.children[:i], parent.children[i+1:]...)
			break
		}
	}
	for _, itemID := range removed {
		delete(c.nodes, itemID)
	}
	c.recomputeLocked(parent)
	sort.Ints(removed)
	return removed, nil
}

func validateID(id int) error {
	if id == ItemNone {
		return ErrInvalidID
	}
	return nil
}

// recomputeLocked recalculates effective weights from n up to the root.
func (c *Cluster) recomputeLocked(n *Node) {
	for cur := n; cur != nil; cur = cur.parent {
		if cur.out {
			cur.total = 0
			continue
		}
		if cur.IsLeaf() {
			cur.total = uint64(cur.weight)
			continue
		}
		var total uint64
		for _, child := range cur.children {
			childTotal := child.Weight()
			if ^uint64(0)-total < childTotal {
				total = ^uint64(0)
				break
			}
			total += childTotal
		}
		cur.total = total
	}
}
