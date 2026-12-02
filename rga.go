package crdt

import (
	"sort"
	"strings"
	"sync"
)

// RGANode is one element in an RGA snapshot. Parent is the zero dot for the
// root, or the ID of the element after which this element was inserted.
// Timestamp is the Lamport timestamp assigned at insertion.
type RGANode struct {
	ID        Dot
	Parent    Dot
	Timestamp uint64
	Value     string
}

// RGATombstone records that Target was deleted by event Delete.
type RGATombstone struct {
	Target Dot
	Delete Dot
}

// RGAState is a complete, transportable RGA snapshot. Delta returns a prefix of
// this representation, selected by the receiver's causal context.
//
// Nodes include tombstones as structural anchors. This is required because
// later elements may have been inserted after a deleted element. Pruned holds
// compact retired deletion markers, which prevent stale duplicate nodes from
// becoming visible after collection.
type RGAState struct {
	Context    VersionVector
	Nodes      []RGANode
	Tombstones []RGATombstone
	Pruned     []Dot
}

// RGADelta is the wire representation returned by Delta and accepted by
// ApplyDelta. It has the same shape as a full state snapshot.
type RGADelta = RGAState

// RGA is a replicated growable array. Elements form a tree rooted at the zero
// dot. A child list is ordered by descending Lamport timestamp, then by
// ascending replica ID, then by ascending counter. A pre-order traversal gives
// the replicated sequence.
//
// RGA is safe for concurrent use.
type RGA struct {
	mu         sync.RWMutex
	replica    ReplicaID
	clock      uint64
	lamport    uint64
	context    VersionVector
	nodes      map[Dot]RGANode
	tombstones map[Dot]Dot
	pruned     map[Dot]struct{}
}

// NewRGA returns an empty sequence owned by replica.
func NewRGA(replica ReplicaID) *RGA {
	return &RGA{
		replica:    replica,
		context:    NewVersionVector(),
		nodes:      make(map[Dot]RGANode),
		tombstones: make(map[Dot]Dot),
		pruned:     make(map[Dot]struct{}),
	}
}

// ReplicaID returns the local replica identifier.
func (r *RGA) ReplicaID() ReplicaID {
	return r.replica
}

func (r *RGA) nextEventLocked() (Dot, uint64) {
	r.clock++
	r.lamport++
	if r.lamport < r.clock {
		r.lamport = r.clock
	}
	dot := Dot{Replica: r.replica, Counter: r.clock}
	r.context.Observe(dot)
	return dot, r.lamport
}

// Insert inserts value into the visible sequence at index. Index zero inserts
// at the head; Len inserts at the tail.
func (r *RGA) Insert(index int, value string) (Dot, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	visible := r.visibleNodesLocked()
	if index < 0 || index > len(visible) {
		return Dot{}, ErrIndexOutOfRange
	}

	anchor := Dot{}
	if index > 0 {
		anchor = visible[index-1].ID
	}
	return r.insertAfterLocked(anchor, value)
}

// InsertAt is an alias for Insert.
func (r *RGA) InsertAt(index int, value string) (Dot, error) {
	return r.Insert(index, value)
}

// InsertAfter inserts value immediately after anchor according to RGA
// semantics. anchor may be the zero dot to insert at the root. Elements
// inserted concurrently after the same anchor are ordered deterministically.
func (r *RGA) InsertAfter(anchor Dot, value string) (Dot, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	if !anchor.IsZero() {
		if _, exists := r.nodes[anchor]; !exists {
			return Dot{}, ErrUnknownAnchor
		}
	}
	return r.insertAfterLocked(anchor, value)
}

// Append inserts value at the visible tail.
func (r *RGA) Append(value string) (Dot, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	visible := r.visibleNodesLocked()
	anchor := Dot{}
	if len(visible) > 0 {
		anchor = visible[len(visible)-1].ID
	}
	return r.insertAfterLocked(anchor, value)
}

func (r *RGA) insertAfterLocked(anchor Dot, value string) (Dot, error) {
	dot, timestamp := r.nextEventLocked()
	r.nodes[dot] = RGANode{
		ID:        dot,
		Parent:    anchor,
		Timestamp: timestamp,
		Value:     value,
	}
	return dot, nil
}

// Delete removes the visible element at index and returns its element ID.
func (r *RGA) Delete(index int) (Dot, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	visible := r.visibleNodesLocked()
	if index < 0 || index >= len(visible) {
		return Dot{}, ErrIndexOutOfRange
	}
	target := visible[index].ID
	r.deleteLocked(target)
	return target, nil
}

// DeleteAt is an alias for Delete.
func (r *RGA) DeleteAt(index int) (Dot, error) {
	return r.Delete(index)
}

// DeleteID tombstones a known element by ID. It returns true when a new
// deletion event was created and false when the element was unknown or already
// deleted.
func (r *RGA) DeleteID(target Dot) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.deleteLocked(target)
}

func (r *RGA) deleteLocked(target Dot) bool {
	if _, exists := r.nodes[target]; !exists {
		return false
	}
	if _, deleted := r.tombstones[target]; deleted {
		return false
	}
	if _, deleted := r.pruned[target]; deleted {
		return false
	}
	deleteEvent, _ := r.nextEventLocked()
	r.tombstones[target] = deleteEvent
	return true
}

// Len returns the number of visible elements.
func (r *RGA) Len() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.visibleNodesLocked())
}

// Values returns visible values in replicated sequence order.
func (r *RGA) Values() []string {
	r.mu.RLock()
	defer r.mu.RUnlock()

	nodes := r.visibleNodesLocked()
	values := make([]string, len(nodes))
	for i, node := range nodes {
		values[i] = node.Value
	}
	return values
}

// Text concatenates the visible sequence values.
func (r *RGA) Text() string {
	return strings.Join(r.Values(), "")
}

// At returns the visible value at index.
func (r *RGA) At(index int) (string, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	nodes := r.visibleNodesLocked()
	if index < 0 || index >= len(nodes) {
		return "", false
	}
	return nodes[index].Value, true
}

// DotAt returns the element ID at visible index.
func (r *RGA) DotAt(index int) (Dot, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	nodes := r.visibleNodesLocked()
	if index < 0 || index >= len(nodes) {
		return Dot{}, false
	}
	return nodes[index].ID, true
}

// Has reports whether a visible element has the supplied ID.
func (r *RGA) Has(id Dot) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()

	if _, exists := r.nodes[id]; !exists {
		return false
	}
	if _, deleted := r.tombstones[id]; deleted {
		return false
	}
	if _, deleted := r.pruned[id]; deleted {
		return false
	}
	return true
}

// NodeCount returns the number of structural elements, including tombstones.
func (r *RGA) NodeCount() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.nodes)
}

// TombstoneCount returns the number of deletion records awaiting collection.
func (r *RGA) TombstoneCount() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.tombstones)
}

// PrunedCount returns the number of compact retired deletion markers.
func (r *RGA) PrunedCount() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.pruned)
}

// Context returns the current causal context.
func (r *RGA) Context() VersionVector {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.context.Clone()
}

// State returns a deterministic full-state snapshot.
func (r *RGA) State() RGAState {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.stateLocked()
}

func (r *RGA) stateLocked() RGAState {
	state := RGAState{
		Context:    r.context.Clone(),
		Nodes:      make([]RGANode, 0, len(r.nodes)),
		Tombstones: make([]RGATombstone, 0, len(r.tombstones)),
		Pruned:     make([]Dot, 0, len(r.pruned)),
	}
	for _, node := range r.nodes {
		state.Nodes = append(state.Nodes, node)
	}
	sort.Slice(state.Nodes, func(i, j int) bool {
		return state.Nodes[i].ID.Compare(state.Nodes[j].ID) < 0
	})
	for target, deleteEvent := range r.tombstones {
		state.Tombstones = append(state.Tombstones, RGATombstone{Target: target, Delete: deleteEvent})
	}
	sort.Slice(state.Tombstones, func(i, j int) bool {
		return state.Tombstones[i].Target.Compare(state.Tombstones[j].Target) < 0
	})
	state.Pruned = sortedDots(r.pruned)
	return state
}

// Delta returns the portion of the state needed by a receiver whose causal
// context is since. The result is safe to duplicate and to apply out of order.
func (r *RGA) Delta(since VersionVector) RGADelta {
	r.mu.RLock()
	defer r.mu.RUnlock()

	delta := RGAState{Context: r.context.Clone()}
	for _, node := range r.nodes {
		if !since.Covers(node.ID) {
			delta.Nodes = append(delta.Nodes, node)
		}
	}
	sort.Slice(delta.Nodes, func(i, j int) bool {
		return delta.Nodes[i].ID.Compare(delta.Nodes[j].ID) < 0
	})

	for target, deleteEvent := range r.tombstones {
		if !since.Covers(target) || !since.Covers(deleteEvent) {
			delta.Tombstones = append(delta.Tombstones, RGATombstone{Target: target, Delete: deleteEvent})
		}
	}
	sort.Slice(delta.Tombstones, func(i, j int) bool {
		return delta.Tombstones[i].Target.Compare(delta.Tombstones[j].Target) < 0
	})

	delta.Pruned = sortedDots(r.pruned)
	return delta
}

// ApplyDelta merges a delta into the array. Applying the same delta more than
// once has no further effect.
func (r *RGA) ApplyDelta(delta RGADelta) error {
	return r.MergeState(delta)
}

// MergeState merges a full snapshot or delta into the array.
func (r *RGA) MergeState(other RGAState) error {
	if err := validateRGAState(other); err != nil {
		return err
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	r.context.MergeInPlace(other.Context)
	for _, node := range other.Nodes {
		r.context.Observe(node.ID)
	}
	for _, tombstone := range other.Tombstones {
		r.context.Observe(tombstone.Target)
		r.context.Observe(tombstone.Delete)
	}
	for _, target := range other.Pruned {
		r.context.Observe(target)
		r.pruned[target] = struct{}{}
		delete(r.tombstones, target)
	}

	for _, tombstone := range other.Tombstones {
		if _, retired := r.pruned[tombstone.Target]; retired {
			continue
		}
		if previous, exists := r.tombstones[tombstone.Target]; !exists || tombstone.Delete.Compare(previous) > 0 {
			r.tombstones[tombstone.Target] = tombstone.Delete
		}
	}

	for _, node := range other.Nodes {
		if previous, exists := r.nodes[node.ID]; exists {
			r.nodes[node.ID] = chooseRGANode(previous, node)
		} else {
			r.nodes[node.ID] = node
		}
	}

	r.advanceClocksLocked(other)
	return nil
}

func validateRGAState(state RGAState) error {
	for _, node := range state.Nodes {
		if !node.ID.validDot() {
			return ErrInvalidState
		}
		if !node.Parent.IsZero() && !node.Parent.validDot() {
			return ErrInvalidState
		}
	}
	for _, tombstone := range state.Tombstones {
		if !tombstone.Target.validDot() || !tombstone.Delete.validDot() {
			return ErrInvalidState
		}
	}
	for _, target := range state.Pruned {
		if !target.validDot() {
			return ErrInvalidState
		}
	}
	return nil
}

func (r *RGA) advanceClocksLocked(state RGAState) {
	if ownCounter := r.context.Get(r.replica); ownCounter > r.clock {
		r.clock = ownCounter
	}
	for _, node := range state.Nodes {
		if node.ID.Replica == r.replica && node.ID.Counter > r.clock {
			r.clock = node.ID.Counter
		}
		if node.Timestamp > r.lamport {
			r.lamport = node.Timestamp
		}
	}
	if maxCounter := r.context.MaxCounter(); maxCounter > r.lamport {
		r.lamport = maxCounter
	}
	if r.lamport < r.clock {
		r.lamport = r.clock
	}
}

func chooseRGANode(a, b RGANode) RGANode {
	return maxRGANode(a, b)
}

func maxRGANode(a, b RGANode) RGANode {
	if compareRGANodeData(a, b) >= 0 {
		return a
	}
	return b
}

func compareRGANodeData(a, b RGANode) int {
	if a.Timestamp != b.Timestamp {
		if a.Timestamp < b.Timestamp {
			return -1
		}
		return 1
	}
	if comparison := a.Parent.Compare(b.Parent); comparison != 0 {
		return comparison
	}
	switch {
	case a.Value < b.Value:
		return -1
	case a.Value > b.Value:
		return 1
	default:
		return 0
	}
}

// Merge merges another RGA into r. The argument remains unchanged.
func (r *RGA) Merge(other *RGA) error {
	if other == nil || other == r {
		return nil
	}
	return r.MergeState(other.State())
}

// Clone returns an independent copy of the array.
func (r *RGA) Clone() *RGA {
	state := r.State()
	clone := NewRGA(r.replica)
	_ = clone.MergeState(state)
	return clone
}

// PruneTombstones collects deletion records whose deletion event is covered by
// every active replica's version vector. Structural nodes are retained because
// later elements may still reference them as anchors.
//
// active must describe all currently participating replicas. An empty map
// performs no collection. Collected targets remain in Pruned so delayed
// duplicate inserts cannot resurrect them.
func (r *RGA) PruneTombstones(active map[ReplicaID]VersionVector) int {
	r.mu.Lock()
	defer r.mu.Unlock()

	pruned := 0
	for target, deleteEvent := range r.tombstones {
		if !allReplicasCover(active, deleteEvent) {
			continue
		}
		r.pruned[target] = struct{}{}
		delete(r.tombstones, target)
		pruned++
	}
	return pruned
}

// GC is an alias for PruneTombstones.
func (r *RGA) GC(active map[ReplicaID]VersionVector) int {
	return r.PruneTombstones(active)
}

func (r *RGA) orderedNodesLocked() []RGANode {
	if len(r.nodes) == 0 {
		return nil
	}

	children := make(map[Dot][]RGANode)
	for _, node := range r.nodes {
		parent := node.Parent
		if !parent.IsZero() {
			if _, exists := r.nodes[parent]; !exists {
				// A child can arrive before its parent during out-of-order
				// delivery. Treat it as a virtual root until the parent arrives.
				parent = Dot{}
			}
		}
		children[parent] = append(children[parent], node)
	}
	for parent := range children {
		sort.Slice(children[parent], func(i, j int) bool {
			return rgaNodeLess(children[parent][i], children[parent][j])
		})
	}

	visited := make(map[Dot]struct{}, len(r.nodes))
	ordered := make([]RGANode, 0, len(r.nodes))
	var walk func(Dot)
	walk = func(parent Dot) {
		for _, node := range children[parent] {
			if _, seen := visited[node.ID]; seen {
				continue
			}
			visited[node.ID] = struct{}{}
			ordered = append(ordered, node)
			walk(node.ID)
		}
	}
	walk(Dot{})

	if len(ordered) != len(r.nodes) {
		// This path is only reachable for malformed cyclic snapshots. Keeping
		// the remaining nodes in a deterministic order still guarantees that
		// all replicas converge on the same sequence.
		remaining := make([]RGANode, 0, len(r.nodes)-len(ordered))
		for _, node := range r.nodes {
			if _, seen := visited[node.ID]; !seen {
				remaining = append(remaining, node)
			}
		}
		sort.Slice(remaining, func(i, j int) bool {
			return rgaNodeLess(remaining[i], remaining[j])
		})
		ordered = append(ordered, remaining...)
	}
	return ordered
}

func (r *RGA) visibleNodesLocked() []RGANode {
	ordered := r.orderedNodesLocked()
	visible := make([]RGANode, 0, len(ordered))
	for _, node := range ordered {
		if _, deleted := r.tombstones[node.ID]; deleted {
			continue
		}
		if _, deleted := r.pruned[node.ID]; deleted {
			continue
		}
		visible = append(visible, node)
	}
	return visible
}

func rgaNodeLess(a, b RGANode) bool {
	if a.Timestamp != b.Timestamp {
		return a.Timestamp > b.Timestamp
	}
	if a.ID.Replica != b.ID.Replica {
		return a.ID.Replica < b.ID.Replica
	}
	if a.ID.Counter != b.ID.Counter {
		return a.ID.Counter < b.ID.Counter
	}
	if comparison := a.Parent.Compare(b.Parent); comparison != 0 {
		return comparison < 0
	}
	return a.Value < b.Value
}
