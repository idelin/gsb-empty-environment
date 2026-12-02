package crdt

import (
	"sort"
	"sync"
)

// ORSetEntry is one Add operation in an OR-Set snapshot. A value may have
// several entries when it was added concurrently by several replicas.
type ORSetEntry struct {
	Dot   Dot
	Value string
}

// ORTombstone records that the Add identified by Add was observed and removed
// by the deletion event Delete.
type ORTombstone struct {
	Add    Dot
	Delete Dot
}

// ORSetState is a complete, transportable OR-Set snapshot. Delta returns a
// prefix of the same representation, selected by the receiver's causal context.
//
// Pruned contains Add dots whose tombstones have been collected. These compact
// markers are deliberately retained so that a delayed duplicate of an old Add
// cannot resurrect a removed value.
type ORSetState struct {
	Context    VersionVector
	Adds       []ORSetEntry
	Tombstones []ORTombstone
	Pruned     []Dot
}

// ORSetDelta is the wire representation returned by Delta and accepted by
// ApplyDelta. It has the same shape as a full state snapshot.
type ORSetDelta = ORSetState

// ORSet is an observed-remove set. Each Add creates a new causal dot. Remove
// tombstones only the dots currently observed for that value; any concurrent
// or later Add has a different dot and therefore survives the merge.
//
// ORSet is safe for concurrent use.
type ORSet struct {
	mu         sync.RWMutex
	replica    ReplicaID
	clock      uint64
	context    VersionVector
	adds       map[Dot]string
	tombstones map[Dot]Dot
	pruned     map[Dot]struct{}
}

// NewORSet returns an empty OR-Set owned by replica.
func NewORSet(replica ReplicaID) *ORSet {
	return &ORSet{
		replica:    replica,
		context:    NewVersionVector(),
		adds:       make(map[Dot]string),
		tombstones: make(map[Dot]Dot),
		pruned:     make(map[Dot]struct{}),
	}
}

// ReplicaID returns the local replica identifier.
func (s *ORSet) ReplicaID() ReplicaID {
	return s.replica
}

func (s *ORSet) nextEventLocked() Dot {
	s.clock++
	dot := Dot{Replica: s.replica, Counter: s.clock}
	s.context.Observe(dot)
	return dot
}

// Add inserts value and returns its newly allocated causal dot. Adding a value
// that is already present is allowed; it creates an additional live dot.
func (s *ORSet) Add(value string) Dot {
	s.mu.Lock()
	defer s.mu.Unlock()

	dot := s.nextEventLocked()
	s.adds[dot] = value
	return dot
}

// AddValue is an alias for Add.
func (s *ORSet) AddValue(value string) Dot {
	return s.Add(value)
}

// Remove removes every dot for value that is currently live on this replica.
// It returns false when no such dot was observed. The deletion is represented
// by one causal event shared by all removed dots.
func (s *ORSet) Remove(value string) bool {
	s.mu.Lock()
	defer s.mu.Unlock()

	var observed []Dot
	for dot, current := range s.adds {
		if current == value {
			observed = append(observed, dot)
		}
	}
	if len(observed) == 0 {
		return false
	}

	deleteEvent := s.nextEventLocked()
	for _, dot := range observed {
		delete(s.adds, dot)
		s.tombstones[dot] = maxDot(s.tombstones[dot], deleteEvent)
	}
	return true
}

// RemoveValue is an alias for Remove.
func (s *ORSet) RemoveValue(value string) bool {
	return s.Remove(value)
}

// Contains reports whether value currently has at least one live dot.
func (s *ORSet) Contains(value string) bool {
	s.mu.RLock()
	defer s.mu.RUnlock()

	for _, current := range s.adds {
		if current == value {
			return true
		}
	}
	return false
}

// Len returns the number of distinct visible values.
func (s *ORSet) Len() int {
	s.mu.RLock()
	defer s.mu.RUnlock()

	values := make(map[string]struct{})
	for _, value := range s.adds {
		values[value] = struct{}{}
	}
	return len(values)
}

// Values returns visible values sorted lexicographically.
func (s *ORSet) Values() []string {
	s.mu.RLock()
	defer s.mu.RUnlock()

	unique := make(map[string]struct{})
	for _, value := range s.adds {
		unique[value] = struct{}{}
	}
	values := make([]string, 0, len(unique))
	for value := range unique {
		values = append(values, value)
	}
	sort.Strings(values)
	return values
}

// Elements is an alias for Values.
func (s *ORSet) Elements() []string {
	return s.Values()
}

// Dots returns the live Add dots for value, sorted deterministically.
func (s *ORSet) Dots(value string) []Dot {
	s.mu.RLock()
	defer s.mu.RUnlock()

	dots := make([]Dot, 0)
	for dot, current := range s.adds {
		if current == value {
			dots = append(dots, dot)
		}
	}
	sort.Slice(dots, func(i, j int) bool {
		return dots[i].Compare(dots[j]) < 0
	})
	return dots
}

// Context returns the current causal context.
func (s *ORSet) Context() VersionVector {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.context.Clone()
}

// State returns a deterministic full-state snapshot.
func (s *ORSet) State() ORSetState {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.stateLocked()
}

func (s *ORSet) stateLocked() ORSetState {
	state := ORSetState{
		Context:    s.context.Clone(),
		Adds:       make([]ORSetEntry, 0, len(s.adds)),
		Tombstones: make([]ORTombstone, 0, len(s.tombstones)),
		Pruned:     make([]Dot, 0, len(s.pruned)),
	}
	for dot, value := range s.adds {
		state.Adds = append(state.Adds, ORSetEntry{Dot: dot, Value: value})
	}
	sort.Slice(state.Adds, func(i, j int) bool {
		return state.Adds[i].Dot.Compare(state.Adds[j].Dot) < 0
	})
	for add, deleteEvent := range s.tombstones {
		state.Tombstones = append(state.Tombstones, ORTombstone{Add: add, Delete: deleteEvent})
	}
	sort.Slice(state.Tombstones, func(i, j int) bool {
		return state.Tombstones[i].Add.Compare(state.Tombstones[j].Add) < 0
	})
	for dot := range s.pruned {
		state.Pruned = append(state.Pruned, dot)
	}
	sort.Slice(state.Pruned, func(i, j int) bool {
		return state.Pruned[i].Compare(state.Pruned[j]) < 0
	})
	return state
}

// Delta returns the portion of the state needed by a receiver whose causal
// context is since. The result is safe to duplicate and to apply out of order.
func (s *ORSet) Delta(since VersionVector) ORSetDelta {
	s.mu.RLock()
	defer s.mu.RUnlock()

	delta := ORSetState{Context: s.context.Clone()}
	for dot, value := range s.adds {
		if !since.Covers(dot) {
			delta.Adds = append(delta.Adds, ORSetEntry{Dot: dot, Value: value})
		}
	}
	sort.Slice(delta.Adds, func(i, j int) bool {
		return delta.Adds[i].Dot.Compare(delta.Adds[j].Dot) < 0
	})

	for add, deleteEvent := range s.tombstones {
		if !since.Covers(add) || !since.Covers(deleteEvent) {
			delta.Tombstones = append(delta.Tombstones, ORTombstone{Add: add, Delete: deleteEvent})
		}
	}
	sort.Slice(delta.Tombstones, func(i, j int) bool {
		return delta.Tombstones[i].Add.Compare(delta.Tombstones[j].Add) < 0
	})

	// Pruned markers are small anti-resurrection summaries. Sending them is
	// inexpensive and makes the delta robust even if the receiver has already
	// discarded the corresponding deletion event.
	delta.Pruned = sortedDots(s.pruned)
	return delta
}

// ApplyDelta merges a delta into the set. Applying the same delta more than
// once has no further effect.
func (s *ORSet) ApplyDelta(delta ORSetDelta) error {
	return s.MergeState(delta)
}

// MergeState merges a full snapshot or delta into the set.
func (s *ORSet) MergeState(other ORSetState) error {
	if err := validateORSetState(other); err != nil {
		return err
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	s.context.MergeInPlace(other.Context)
	for _, entry := range other.Adds {
		s.context.Observe(entry.Dot)
	}
	for _, tombstone := range other.Tombstones {
		s.context.Observe(tombstone.Add)
		s.context.Observe(tombstone.Delete)
	}
	for _, dot := range other.Pruned {
		s.context.Observe(dot)
		s.pruned[dot] = struct{}{}
		delete(s.adds, dot)
		delete(s.tombstones, dot)
	}

	for _, tombstone := range other.Tombstones {
		if _, retired := s.pruned[tombstone.Add]; retired {
			continue
		}
		delete(s.adds, tombstone.Add)
		if previous, exists := s.tombstones[tombstone.Add]; !exists || tombstone.Delete.Compare(previous) > 0 {
			s.tombstones[tombstone.Add] = tombstone.Delete
		}
	}

	for _, entry := range other.Adds {
		if _, retired := s.pruned[entry.Dot]; retired {
			continue
		}
		if _, removed := s.tombstones[entry.Dot]; removed {
			continue
		}
		// A correct dot has exactly one value. Choosing the smaller value on a
		// conflicting duplicate keeps the join deterministic.
		if previous, exists := s.adds[entry.Dot]; !exists || entry.Value < previous {
			s.adds[entry.Dot] = entry.Value
		}
	}

	if ownCounter := s.context.Get(s.replica); ownCounter > s.clock {
		s.clock = ownCounter
	}
	return nil
}

func validateORSetState(state ORSetState) error {
	for _, entry := range state.Adds {
		if !entry.Dot.validDot() {
			return ErrInvalidState
		}
	}
	for _, tombstone := range state.Tombstones {
		if !tombstone.Add.validDot() || !tombstone.Delete.validDot() {
			return ErrInvalidState
		}
	}
	for _, dot := range state.Pruned {
		if !dot.validDot() {
			return ErrInvalidState
		}
	}
	return nil
}

// Merge merges another OR-Set into s. The argument remains unchanged.
func (s *ORSet) Merge(other *ORSet) error {
	if other == nil || other == s {
		return nil
	}
	return s.MergeState(other.State())
}

// Clone returns an independent copy of the set.
func (s *ORSet) Clone() *ORSet {
	state := s.State()
	clone := NewORSet(s.replica)
	_ = clone.MergeState(state)
	return clone
}

// TombstoneCount returns the number of deletion records still awaiting safe
// collection.
func (s *ORSet) TombstoneCount() int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.tombstones)
}

// PrunedCount returns the number of compact retired-dot markers.
func (s *ORSet) PrunedCount() int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.pruned)
}

// PruneTombstones collects deletion records whose deletion event is covered by
// every active replica's version vector. It returns the number of collected
// tombstones.
//
// active must describe all currently participating replicas. An empty map is
// treated as "no confirmed active replicas" and performs no collection. The
// compact retired dots remain, so delayed old Adds still cannot resurrect
// values.
func (s *ORSet) PruneTombstones(active map[ReplicaID]VersionVector) int {
	s.mu.Lock()
	defer s.mu.Unlock()

	pruned := 0
	for add, deleteEvent := range s.tombstones {
		if !allReplicasCover(active, deleteEvent) {
			continue
		}
		s.pruned[add] = struct{}{}
		delete(s.tombstones, add)
		delete(s.adds, add)
		pruned++
	}
	return pruned
}

// GC is an alias for PruneTombstones.
func (s *ORSet) GC(active map[ReplicaID]VersionVector) int {
	return s.PruneTombstones(active)
}
