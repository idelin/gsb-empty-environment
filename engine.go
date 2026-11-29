package rangelease

import (
	"fmt"
	"sort"
	"sync"
)

// Engine owns the global ordered range table and serializes all range-table,
// lease, and MVCC mutations. Serializing commits is what makes a lease
// transfer able to fence every preceding write: by the time transfer changes
// the lease, all prior writes have been applied and recorded in the MVCC
// store.
type Engine struct {
	mu     sync.RWMutex
	ranges []*rangeState
	nextID RangeID
}

// NewEngine creates an engine whose initial range covers [MinKey, MaxKey).
// If replicas is empty, the range starts with an empty replica set and the
// first successful lease acquisition bootstraps it with that replica. This is
// convenient for single-replica tests; callers that exercise follower reads or
// merge replica-set validation should pass an explicit replica set. NewEngine
// panics if a non-empty replica set contains an empty or duplicate ID.
func NewEngine(replicas ...ReplicaID) *Engine {
	var normalized []ReplicaID
	if len(replicas) > 0 {
		var err error
		normalized, err = normalizeReplicas(replicas)
		if err != nil {
			panic(err)
		}
	}
	e := &Engine{nextID: 2}
	e.ranges = []*rangeState{newRangeState(1, MinKey, MaxKey, normalized)}
	return e
}

// NewEngineWithReplicas is the slice-friendly constructor.
func NewEngineWithReplicas(replicas []ReplicaID) *Engine {
	return NewEngine(replicas...)
}

// New is an alias for NewEngine.
func New(replicas ...ReplicaID) *Engine { return NewEngine(replicas...) }

// Ranges returns a stable, sorted snapshot of all ranges.
func (e *Engine) Ranges() []Range {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]Range, len(e.ranges))
	for i, r := range e.ranges {
		out[i] = r.cloneSnapshot()
	}
	return out
}

// Range returns a snapshot of one range.
func (e *Engine) Range(id RangeID) (Range, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return Range{}, ErrRangeNotFound
	}
	return e.ranges[idx].cloneSnapshot(), nil
}

// RangeCount returns the number of ranges in the route table.
func (e *Engine) RangeCount() int {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return len(e.ranges)
}

// FindRange returns the range containing key.
func (e *Engine) FindRange(key Key) (Range, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	idx, err := e.findRangeIndexByKeyLocked(key)
	if err != nil {
		return Range{}, err
	}
	return e.ranges[idx].cloneSnapshot(), nil
}

// FindRangeID returns the ID of the range containing key.
func (e *Engine) FindRangeID(key Key) (RangeID, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	idx, err := e.findRangeIndexByKeyLocked(key)
	if err != nil {
		return 0, err
	}
	return e.ranges[idx].snapshot.ID, nil
}

// Validate checks the global route-table invariants: sorted, gapless,
// non-overlapping, IDs unique, and exact coverage of [MinKey, MaxKey).
func (e *Engine) Validate() error {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return validateRangeStates(e.ranges)
}

// SetReplicas replaces a range's replica set. The set is validated and may not
// remove the current leaseholder. This is primarily useful for bootstrapping
// tests and topology changes.
func (e *Engine) SetReplicas(id RangeID, replicas []ReplicaID) error {
	normalized, err := normalizeReplicas(replicas)
	if err != nil {
		return err
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return ErrRangeNotFound
	}
	r := e.ranges[idx]
	if r.snapshot.Lease != nil && !containsReplica(normalized, r.snapshot.Lease.Holder) {
		return fmt.Errorf("%w: leaseholder %q would be removed", ErrInvalidReplicaSet, r.snapshot.Lease.Holder)
	}
	oldStates := r.snapshot.ReplicaStates
	r.snapshot.Replicas = cloneReplicas(normalized)
	r.snapshot.ReplicaStates = make(map[ReplicaID]ReplicaProgress, len(normalized))
	for _, replica := range normalized {
		progress, ok := oldStates[replica]
		if !ok {
			progress = ReplicaProgress{
				ClosedTS:  r.snapshot.ClosedTS,
				AppliedTS: r.snapshot.ClosedTS,
			}
		}
		r.snapshot.ReplicaStates[replica] = progress
	}
	return nil
}

// AddReplica adds a replica to a range. It is idempotent.
func (e *Engine) AddReplica(id RangeID, replica ReplicaID) error {
	if replica == "" {
		return fmt.Errorf("%w: empty replica ID", ErrInvalidReplicaSet)
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return ErrRangeNotFound
	}
	r := e.ranges[idx]
	if containsReplica(r.snapshot.Replicas, replica) {
		return nil
	}
	r.snapshot.Replicas = append(r.snapshot.Replicas, replica)
	if r.snapshot.ReplicaStates == nil {
		r.snapshot.ReplicaStates = make(map[ReplicaID]ReplicaProgress)
	}
	r.snapshot.ReplicaStates[replica] = ReplicaProgress{
		ClosedTS:  r.snapshot.ClosedTS,
		AppliedTS: r.snapshot.ClosedTS,
	}
	return nil
}

// ReplicaProgress returns a replica's local closed/applied progress.
func (e *Engine) ReplicaProgress(id RangeID, replica ReplicaID) (ReplicaProgress, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return ReplicaProgress{}, ErrRangeNotFound
	}
	r := e.ranges[idx]
	if !containsReplica(r.snapshot.Replicas, replica) {
		return ReplicaProgress{}, ErrReplicaNotInRange
	}
	return r.snapshot.ReplicaStates[replica], nil
}

// SetFollowerProgress updates a follower's local progress. It can model a
// follower that has received a closed-timestamp promise but has not yet
// applied all data (or vice versa). closedTS may never exceed the leader's
// closed timestamp. This method is intended for tests and lag simulation.
func (e *Engine) SetFollowerProgress(id RangeID, replica ReplicaID, progress ReplicaProgress) error {
	if progress.ClosedTS < 0 || progress.AppliedTS < 0 {
		return ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return ErrRangeNotFound
	}
	r := e.ranges[idx]
	if !containsReplica(r.snapshot.Replicas, replica) {
		return ErrReplicaNotInRange
	}
	if r.snapshot.Lease != nil && r.snapshot.Lease.Holder == replica {
		return fmt.Errorf("%w: cannot lag the leaseholder", ErrInvalidLease)
	}
	if progress.ClosedTS > r.snapshot.ClosedTS {
		return ErrClosedTimestampRegression
	}
	r.snapshot.ReplicaStates[replica] = progress
	return nil
}

func (e *Engine) findRangeIndexByIDLocked(id RangeID) int {
	for i, r := range e.ranges {
		if r.snapshot.ID == id {
			return i
		}
	}
	return -1
}

func (e *Engine) findRangeIndexByKeyLocked(key Key) (int, error) {
	if key < MinKey || key >= MaxKey {
		return -1, ErrKeyOutOfBounds
	}
	idx := sort.Search(len(e.ranges), func(i int) bool {
		return e.ranges[i].snapshot.EndKey > key
	})
	if idx >= len(e.ranges) || key < e.ranges[idx].snapshot.StartKey {
		return -1, ErrRangeCoverage
	}
	return idx, nil
}

func validateRangeStates(ranges []*rangeState) error {
	if len(ranges) == 0 {
		return fmt.Errorf("%w: empty table", ErrRangeCoverage)
	}
	seenIDs := make(map[RangeID]struct{}, len(ranges))
	prevEnd := MinKey
	for i, r := range ranges {
		s := r.snapshot
		if s.StartKey < MinKey || s.EndKey > MaxKey {
			return fmt.Errorf("%w: %s outside keyspace", ErrInvalidRange, formatRange(s))
		}
		if s.StartKey >= s.EndKey {
			return fmt.Errorf("%w: %s empty or reversed", ErrInvalidRange, formatRange(s))
		}
		if _, ok := seenIDs[s.ID]; ok {
			return fmt.Errorf("%w: duplicate ID %d", ErrInvalidRange, s.ID)
		}
		seenIDs[s.ID] = struct{}{}
		if i == 0 {
			if s.StartKey != MinKey {
				return fmt.Errorf("%w: first range starts at %q", ErrRangeGap, s.StartKey)
			}
		} else {
			if s.StartKey < prevEnd {
				return fmt.Errorf("%w: %s", ErrRangeOverlap, formatRange(s))
			}
			if s.StartKey > prevEnd {
				return fmt.Errorf("%w: between %q and %q", ErrRangeGap, prevEnd, s.StartKey)
			}
		}
		if len(s.Replicas) > 0 {
			if _, err := normalizeReplicas(s.Replicas); err != nil {
				return fmt.Errorf("%w: %s: %v", ErrInvalidRange, formatRange(s), err)
			}
		}
		if s.Lease != nil {
			if err := s.Lease.Validate(); err != nil {
				return fmt.Errorf("%w: %s: %v", ErrInvalidRange, formatRange(s), err)
			}
			if len(s.Replicas) > 0 && !containsReplica(s.Replicas, s.Lease.Holder) {
				return fmt.Errorf("%w: %s leaseholder is not a replica", ErrInvalidRange, formatRange(s))
			}
		}
		prevEnd = s.EndKey
	}
	if prevEnd != MaxKey {
		return fmt.Errorf("%w: last range ends at %q", ErrRangeGap, prevEnd)
	}
	return nil
}

func (e *Engine) requireRangeLocked(id RangeID) (*rangeState, int, error) {
	idx := e.findRangeIndexByIDLocked(id)
	if idx < 0 {
		return nil, -1, ErrRangeNotFound
	}
	return e.ranges[idx], idx, nil
}

func (e *Engine) requireReplicaLocked(r *rangeState, replica ReplicaID) error {
	if len(r.snapshot.Replicas) == 0 {
		r.snapshot.Replicas = []ReplicaID{replica}
		if r.snapshot.ReplicaStates == nil {
			r.snapshot.ReplicaStates = make(map[ReplicaID]ReplicaProgress)
		}
		r.snapshot.ReplicaStates[replica] = ReplicaProgress{
			ClosedTS:  r.snapshot.ClosedTS,
			AppliedTS: r.snapshot.ClosedTS,
		}
		return nil
	}
	if !containsReplica(r.snapshot.Replicas, replica) {
		return ErrReplicaNotInRange
	}
	return nil
}
