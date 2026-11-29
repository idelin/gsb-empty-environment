package rangelease

import "sort"

// ClosedTimestamp returns a range's current closed timestamp.
func (e *Engine) ClosedTimestamp(id RangeID) (Timestamp, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return 0, err
	}
	return r.snapshot.ClosedTS, nil
}

// ClosedTs is an alias for ClosedTimestamp.
func (e *Engine) ClosedTs(id RangeID) (Timestamp, error) {
	return e.ClosedTimestamp(id)
}

// AdvanceClosedTimestamp advances a range's closed timestamp. Only the
// leaseholder may do so. The new timestamp must be within the lease and must
// not move backwards. The engine models a synchronous broadcast: every replica
// receives the promise and its local closed/applied progress catches up.
func (e *Engine) AdvanceClosedTimestamp(id RangeID, replica ReplicaID, ts Timestamp) (Timestamp, error) {
	if ts < 0 {
		return 0, ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return 0, err
	}
	if !containsReplica(r.snapshot.Replicas, replica) {
		return 0, ErrReplicaNotInRange
	}
	if err := e.ensureActiveLeaseLocked(r, replica, ts); err != nil {
		return 0, err
	}
	if ts < r.snapshot.ClosedTS {
		return 0, ErrClosedTimestampRegression
	}

	r.snapshot.ClosedTS = ts
	for member, progress := range r.snapshot.ReplicaStates {
		progress.ClosedTS = ts
		if progress.AppliedTS < ts {
			progress.AppliedTS = ts
		}
		r.snapshot.ReplicaStates[member] = progress
	}
	return ts, nil
}

// BroadcastClosedTimestamp is an alias for AdvanceClosedTimestamp.
func (e *Engine) BroadcastClosedTimestamp(id RangeID, replica ReplicaID, ts Timestamp) (Timestamp, error) {
	return e.AdvanceClosedTimestamp(id, replica, ts)
}

// Write appends a version. If ts is at or below the range's closed timestamp,
// the engine advances the assigned write timestamp to ClosedTS+1 and returns
// that assigned timestamp. The leaseholder must issue the write and the
// assigned timestamp must remain inside its lease.
func (e *Engine) Write(id RangeID, replica ReplicaID, key Key, value []byte, ts Timestamp) (Timestamp, error) {
	return e.WriteWithOptions(id, replica, key, value, ts, WriteOptions{})
}

// WriteStrict is Write in strict mode: a timestamp at or below ClosedTS is
// rejected with ErrWriteBelowClosedTimestamp rather than advanced.
func (e *Engine) WriteStrict(id RangeID, replica ReplicaID, key Key, value []byte, ts Timestamp) (Timestamp, error) {
	return e.WriteWithOptions(id, replica, key, value, ts, StrictWrite)
}

// WriteWithOptions appends a version with explicit closed-timestamp handling.
func (e *Engine) WriteWithOptions(id RangeID, replica ReplicaID, key Key, value []byte, ts Timestamp, opts WriteOptions) (Timestamp, error) {
	if ts < 0 {
		return 0, ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return 0, err
	}
	if !r.snapshot.ContainsKey(key) {
		return 0, ErrWriteOutsideRange
	}
	return e.writeLocked(r, replica, key, value, ts, false, opts)
}

// Delete appends a tombstone using the same timestamp fence as Write.
func (e *Engine) Delete(id RangeID, replica ReplicaID, key Key, ts Timestamp) (Timestamp, error) {
	return e.DeleteWithOptions(id, replica, key, ts, WriteOptions{})
}

// DeleteWithOptions appends a tombstone with explicit closed-timestamp
// handling.
func (e *Engine) DeleteWithOptions(id RangeID, replica ReplicaID, key Key, ts Timestamp, opts WriteOptions) (Timestamp, error) {
	if ts < 0 {
		return 0, ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return 0, err
	}
	if !r.snapshot.ContainsKey(key) {
		return 0, ErrWriteOutsideRange
	}
	return e.writeLocked(r, replica, key, nil, ts, true, opts)
}

// Put routes key to its range and writes through the current leaseholder.
func (e *Engine) Put(key Key, value []byte, ts Timestamp) (Timestamp, error) {
	return e.PutWithOptions(key, value, ts, WriteOptions{})
}

// PutWithOptions is Put with explicit closed-timestamp handling.
func (e *Engine) PutWithOptions(key Key, value []byte, ts Timestamp, opts WriteOptions) (Timestamp, error) {
	if ts < 0 {
		return 0, ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	idx, err := e.findRangeIndexByKeyLocked(key)
	if err != nil {
		return 0, err
	}
	r := e.ranges[idx]
	if r.snapshot.Lease == nil {
		return 0, ErrNoLeaseholder
	}
	return e.writeLocked(r, r.snapshot.Lease.Holder, key, value, ts, false, opts)
}

func (e *Engine) writeLocked(r *rangeState, replica ReplicaID, key Key, value []byte, ts Timestamp, tombstone bool, opts WriteOptions) (Timestamp, error) {
	if !containsReplica(r.snapshot.Replicas, replica) {
		return 0, ErrReplicaNotInRange
	}
	if r.snapshot.Lease == nil {
		return 0, ErrNoLeaseholder
	}
	if r.snapshot.Lease.Holder != replica {
		return 0, ErrNotLeaseholder
	}

	assigned := ts
	if assigned <= r.snapshot.ClosedTS {
		if opts.RejectBelowClosed {
			return 0, ErrWriteBelowClosedTimestamp
		}
		if r.snapshot.ClosedTS == MaxTimestamp {
			return 0, ErrTimestampOverflow
		}
		assigned = r.snapshot.ClosedTS + 1
	}
	if err := e.ensureActiveLeaseLocked(r, replica, assigned); err != nil {
		return 0, err
	}

	versions := r.versions[key]
	pos := sort.Search(len(versions), func(i int) bool {
		return versions[i].Timestamp >= assigned
	})
	version := Version{
		Timestamp: assigned,
		Value:     cloneBytes(value),
		Deleted:   tombstone,
	}
	if pos < len(versions) && versions[pos].Timestamp == assigned {
		versions[pos] = version
	} else {
		versions = append(versions, Version{})
		copy(versions[pos+1:], versions[pos:])
		versions[pos] = version
	}
	r.versions[key] = versions

	for member, progress := range r.snapshot.ReplicaStates {
		if progress.AppliedTS < assigned {
			progress.AppliedTS = assigned
		}
		r.snapshot.ReplicaStates[member] = progress
	}
	return assigned, nil
}

// Read reads key through replica. The leaseholder may serve a local
// linearizable read. A follower may serve only when readTS is covered by both
// its local closed timestamp and its applied log position; otherwise the
// caller receives ErrRedirectToLeaseholder.
func (e *Engine) Read(id RangeID, replica ReplicaID, key Key, readTS Timestamp) ([]byte, bool, error) {
	if readTS < 0 {
		return nil, false, ErrInvalidTimestamp
	}
	e.mu.RLock()
	defer e.mu.RUnlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return nil, false, err
	}
	return e.readLocked(r, replica, key, readTS)
}

// FollowerRead is the follower-read entry point. It has the same guard as
// Read: a read above the replica's local closed/applied position is redirected
// to the leaseholder rather than served stale or unsafe.
func (e *Engine) FollowerRead(id RangeID, replica ReplicaID, key Key, readTS Timestamp) ([]byte, bool, error) {
	return e.Read(id, replica, key, readTS)
}

// Get is an alias for Read.
func (e *Engine) Get(id RangeID, replica ReplicaID, key Key, readTS Timestamp) ([]byte, bool, error) {
	return e.Read(id, replica, key, readTS)
}

// ReadKey routes key to its range and performs a guarded read through replica.
func (e *Engine) ReadKey(key Key, replica ReplicaID, readTS Timestamp) ([]byte, bool, error) {
	if readTS < 0 {
		return nil, false, ErrInvalidTimestamp
	}
	e.mu.RLock()
	defer e.mu.RUnlock()
	idx, err := e.findRangeIndexByKeyLocked(key)
	if err != nil {
		return nil, false, err
	}
	return e.readLocked(e.ranges[idx], replica, key, readTS)
}

// FollowerReadKey is ReadKey under the follower-read name.
func (e *Engine) FollowerReadKey(key Key, replica ReplicaID, readTS Timestamp) ([]byte, bool, error) {
	return e.ReadKey(key, replica, readTS)
}

func (e *Engine) readLocked(r *rangeState, replica ReplicaID, key Key, readTS Timestamp) ([]byte, bool, error) {
	if !containsReplica(r.snapshot.Replicas, replica) {
		return nil, false, ErrReplicaNotInRange
	}
	if !r.snapshot.ContainsKey(key) {
		return nil, false, ErrWriteOutsideRange
	}

	lease := r.snapshot.Lease
	if lease == nil || lease.Holder != replica || !lease.Contains(readTS) {
		progress := r.snapshot.ReplicaStates[replica]
		if readTS > progress.ClosedTS {
			return nil, false, ErrRedirectToLeaseholder
		}
		if readTS > progress.AppliedTS {
			return nil, false, ErrRedirectToLeaseholder
		}
	}

	value, found, _ := readVersionsAt(r.versions[key], readTS)
	return value, found, nil
}
