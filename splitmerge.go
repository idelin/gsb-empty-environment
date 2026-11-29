package rangelease

import (
	"fmt"
	"sort"
)

// Split atomically divides a range at a key. It accepts either Split(splitKey),
// which routes the key to its range, or Split(rangeID, splitKey). Prefer
// SplitAt/SplitRange when the caller already knows which form it has.
//
// The left range retains the original ID; the right range receives a fresh ID
// and copies the original range's lease, committed MVCC versions, closed
// timestamp, replica set, and follower progress. No partial route-table
// mutation is visible if validation fails.
func (e *Engine) Split(target any, splitKey ...Key) (Range, Range, error) {
	switch value := target.(type) {
	case string:
		if len(splitKey) != 0 {
			return Range{}, Range{}, fmt.Errorf("%w: key-only split takes exactly one argument", ErrSplitKeyOutOfRange)
		}
		return e.SplitAt(value)
	case uint64:
		if len(splitKey) != 1 {
			return Range{}, Range{}, fmt.Errorf("%w: range split requires a split key", ErrSplitKeyOutOfRange)
		}
		return e.SplitRange(RangeID(value), splitKey[0])
	case uint32:
		if len(splitKey) != 1 {
			return Range{}, Range{}, fmt.Errorf("%w: range split requires a split key", ErrSplitKeyOutOfRange)
		}
		return e.SplitRange(RangeID(value), splitKey[0])
	case uint:
		if len(splitKey) != 1 {
			return Range{}, Range{}, fmt.Errorf("%w: range split requires a split key", ErrSplitKeyOutOfRange)
		}
		return e.SplitRange(RangeID(value), splitKey[0])
	case int:
		if len(splitKey) != 1 || value < 0 {
			return Range{}, Range{}, fmt.Errorf("%w: invalid range ID or missing split key", ErrSplitKeyOutOfRange)
		}
		return e.SplitRange(RangeID(value), splitKey[0])
	case int64:
		if len(splitKey) != 1 || value < 0 {
			return Range{}, Range{}, fmt.Errorf("%w: invalid range ID or missing split key", ErrSplitKeyOutOfRange)
		}
		return e.SplitRange(RangeID(value), splitKey[0])
	default:
		return Range{}, Range{}, fmt.Errorf("%w: unsupported split target %T", ErrSplitKeyOutOfRange, target)
	}
}

// SplitRange splits a known range ID at splitKey.
func (e *Engine) SplitRange(id RangeID, splitKey Key) (Range, Range, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	r, idx, err := e.requireRangeLocked(id)
	if err != nil {
		return Range{}, Range{}, err
	}
	return e.splitLocked(r, idx, splitKey)
}

// SplitAt routes splitKey to its current range and splits it.
func (e *Engine) SplitAt(splitKey Key) (Range, Range, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	idx, err := e.findRangeIndexByKeyLocked(splitKey)
	if err != nil {
		return Range{}, Range{}, err
	}
	return e.splitLocked(e.ranges[idx], idx, splitKey)
}

func (e *Engine) splitLocked(left *rangeState, idx int, splitKey Key) (Range, Range, error) {
	if splitKey <= left.snapshot.StartKey || splitKey >= left.snapshot.EndKey {
		return Range{}, Range{}, ErrSplitKeyOutOfRange
	}
	if e.nextID == 0 {
		return Range{}, Range{}, fmt.Errorf("%w: range ID space exhausted", ErrInvalidRange)
	}

	right := newRangeState(
		e.nextID,
		splitKey,
		left.snapshot.EndKey,
		left.snapshot.Replicas,
	)
	right.snapshot.ClosedTS = left.snapshot.ClosedTS
	right.maxEpoch = left.maxEpoch
	if left.snapshot.Lease != nil {
		lease := *left.snapshot.Lease
		right.snapshot.Lease = &lease
	}
	for replica, progress := range left.snapshot.ReplicaStates {
		right.snapshot.ReplicaStates[replica] = progress
	}

	leftVersions := make(map[Key][]Version)
	rightVersions := make(map[Key][]Version)
	for key, versions := range left.versions {
		if key < splitKey {
			leftVersions[key] = versions
		} else {
			rightVersions[key] = versions
		}
	}

	// Build the complete candidate table before touching the live table.
	candidate := make([]*rangeState, 0, len(e.ranges)+1)
	candidate = append(candidate, e.ranges[:idx+1]...)
	candidate = append(candidate, right)
	candidate = append(candidate, e.ranges[idx+1:]...)

	leftEnd := left.snapshot.EndKey
	left.versions = leftVersions
	left.snapshot.EndKey = splitKey
	right.versions = rightVersions
	if err := validateRangeStates(candidate); err != nil {
		left.versions = mergeVersionMaps(leftVersions, rightVersions)
		left.snapshot.EndKey = leftEnd
		return Range{}, Range{}, err
	}

	e.ranges = candidate
	e.nextID++
	return left.cloneSnapshot(), right.cloneSnapshot(), nil
}

// Merge atomically merges adjacent left and right ranges. It requires
// left.EndKey == right.StartKey, physical adjacency in the route table, and
// identical replica sets. The merged range keeps the left ID, concatenates the
// disjoint MVCC histories, and takes the minimum closed timestamp to avoid
// promising reads that one side cannot serve.
func (e *Engine) Merge(leftID, rightID RangeID) (Range, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if leftID == rightID {
		return Range{}, fmt.Errorf("%w: cannot merge a range with itself", ErrRangesNotAdjacent)
	}
	leftIdx := e.findRangeIndexByIDLocked(leftID)
	rightIdx := e.findRangeIndexByIDLocked(rightID)
	if leftIdx < 0 {
		return Range{}, ErrRangeNotFound
	}
	if rightIdx < 0 {
		return Range{}, ErrRangeNotFound
	}
	left := e.ranges[leftIdx]
	right := e.ranges[rightIdx]
	if rightIdx != leftIdx+1 || left.snapshot.EndKey != right.snapshot.StartKey {
		return Range{}, ErrRangesNotAdjacent
	}
	if !sameReplicaSet(left.snapshot.Replicas, right.snapshot.Replicas) {
		return Range{}, ErrReplicaSetsMismatch
	}
	if len(left.snapshot.Replicas) > 0 {
		if _, err := normalizeReplicas(left.snapshot.Replicas); err != nil {
			return Range{}, err
		}
	}

	mergedLease, err := mergeLeases(left.snapshot.Lease, right.snapshot.Lease)
	if err != nil {
		return Range{}, err
	}

	mergedVersions := mergeVersionMaps(left.versions, right.versions)
	mergedStates := make(map[ReplicaID]ReplicaProgress, len(left.snapshot.Replicas))
	for _, replica := range left.snapshot.Replicas {
		lp := left.snapshot.ReplicaStates[replica]
		rp := right.snapshot.ReplicaStates[replica]
		mergedStates[replica] = ReplicaProgress{
			ClosedTS:  minTimestamp(lp.ClosedTS, rp.ClosedTS),
			AppliedTS: minTimestamp(lp.AppliedTS, rp.AppliedTS),
		}
	}

	merged := &rangeState{
		versions: mergedVersions,
		maxEpoch: maxUint64(left.maxEpoch, right.maxEpoch),
	}
	merged.snapshot = Range{
		ID:            left.snapshot.ID,
		StartKey:      left.snapshot.StartKey,
		EndKey:        right.snapshot.EndKey,
		Replicas:      cloneReplicas(left.snapshot.Replicas),
		Lease:         mergedLease,
		ClosedTS:      minTimestamp(left.snapshot.ClosedTS, right.snapshot.ClosedTS),
		ReplicaStates: mergedStates,
	}

	candidate := make([]*rangeState, 0, len(e.ranges)-1)
	candidate = append(candidate, e.ranges[:leftIdx]...)
	candidate = append(candidate, merged)
	candidate = append(candidate, e.ranges[rightIdx+1:]...)
	if err := validateRangeStates(candidate); err != nil {
		return Range{}, err
	}

	e.ranges = candidate
	return merged.cloneSnapshot(), nil
}

// MergeRanges is an alias for Merge.
func (e *Engine) MergeRanges(leftID, rightID RangeID) (Range, error) {
	return e.Merge(leftID, rightID)
}

func mergeLeases(left, right *Lease) (*Lease, error) {
	if left == nil && right == nil {
		return nil, nil
	}
	if left == nil {
		lease := *right
		return &lease, nil
	}
	if right == nil {
		lease := *left
		return &lease, nil
	}
	if left.Holder != right.Holder {
		return nil, ErrLeaseConflict
	}
	if left.Expiration < right.Start || right.Expiration < left.Start {
		return nil, ErrLeaseConflict
	}
	lease := Lease{
		Holder:     left.Holder,
		Start:      minTimestamp(left.Start, right.Start),
		Expiration: maxTimestamp(left.Expiration, right.Expiration),
		Type:       left.Type,
		Epoch:      maxUint64(left.Epoch, right.Epoch),
	}
	if right.Type == EpochBased {
		lease.Type = EpochBased
	}
	return &lease, nil
}

func mergeVersionMaps(left, right map[Key][]Version) map[Key][]Version {
	out := make(map[Key][]Version, len(left)+len(right))
	for key, versions := range left {
		out[key] = cloneVersions(versions)
	}
	for key, versions := range right {
		existing := out[key]
		for _, version := range versions {
			inserted := false
			for i := range existing {
				if existing[i].Timestamp == version.Timestamp {
					existing[i] = cloneVersion(version)
					inserted = true
					break
				}
			}
			if !inserted {
				existing = append(existing, cloneVersion(version))
			}
		}
		sort.Slice(existing, func(i, j int) bool {
			return existing[i].Timestamp < existing[j].Timestamp
		})
		out[key] = existing
	}
	return out
}

func cloneVersion(version Version) Version {
	version.Value = cloneBytes(version.Value)
	return version
}

func minTimestamp(a, b Timestamp) Timestamp {
	if a < b {
		return a
	}
	return b
}

func maxTimestamp(a, b Timestamp) Timestamp {
	if a > b {
		return a
	}
	return b
}

func maxUint64(a, b uint64) uint64 {
	if a > b {
		return a
	}
	return b
}
