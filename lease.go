package rangelease

import "fmt"

// Lease returns the current lease for a range.
func (e *Engine) Lease(id RangeID) (Lease, bool, error) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return Lease{}, false, err
	}
	if r.snapshot.Lease == nil {
		return Lease{}, false, nil
	}
	return *r.snapshot.Lease, true, nil
}

// Leaseholder returns the current leaseholder, if any.
func (e *Engine) Leaseholder(id RangeID) (ReplicaID, bool, error) {
	lease, ok, err := e.Lease(id)
	if err != nil || !ok {
		return "", ok, err
	}
	return lease.Holder, true, nil
}

// AcquireLease installs an expiration-based lease. A different replica may
// acquire only when start >= the current lease's Expiration. Re-acquisition by
// the current holder is a renewal and may overlap its own previous interval.
func (e *Engine) AcquireLease(id RangeID, replica ReplicaID, start, expiration Timestamp) (Lease, error) {
	return e.AcquireLeaseWithOptions(id, replica, start, expiration, LeaseOptions{})
}

// AcquireEpochLease installs an epoch-based lease. epoch must be greater than
// the current epoch when replacing another replica's lease. Passing zero
// auto-allocates the next epoch.
func (e *Engine) AcquireEpochLease(id RangeID, replica ReplicaID, start, expiration Timestamp, epoch uint64) (Lease, error) {
	return e.AcquireLeaseWithOptions(id, replica, start, expiration, LeaseOptions{
		Type:  EpochBased,
		Epoch: epoch,
	})
}

// AcquireLeaseWithOptions installs a lease with the requested lease type.
func (e *Engine) AcquireLeaseWithOptions(id RangeID, replica ReplicaID, start, expiration Timestamp, opts LeaseOptions) (Lease, error) {
	if start < 0 || expiration < 0 {
		return Lease{}, ErrInvalidTimestamp
	}
	newLease := Lease{
		Holder:     replica,
		Start:      start,
		Expiration: expiration,
		Type:       opts.Type,
		Epoch:      opts.Epoch,
	}
	if err := newLease.Validate(); err != nil {
		return Lease{}, err
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return Lease{}, err
	}
	if err := e.requireReplicaLocked(r, replica); err != nil {
		return Lease{}, err
	}

	prev := r.snapshot.Lease
	epoch := opts.Epoch
	if opts.Type == EpochBased {
		epochFloor := r.maxEpoch
		if prev != nil && prev.Epoch > epochFloor {
			epochFloor = prev.Epoch
		}
		if epoch == 0 {
			if epochFloor == ^uint64(0) {
				return Lease{}, fmt.Errorf("%w: epoch exhausted", ErrLeaseOverlap)
			}
			epoch = epochFloor + 1
		} else if epoch <= epochFloor {
			return Lease{}, fmt.Errorf("%w: got %d, current %d", ErrStaleEpoch, epoch, epochFloor)
		}
		newLease.Epoch = epoch
	}

	if prev != nil {
		if replica == prev.Holder {
			// A renewal by the same replica may overlap its own prior lease.
			if start < prev.Start {
				return Lease{}, fmt.Errorf("%w: renewal starts before current lease", ErrInvalidLease)
			}
			if expiration <= prev.Expiration {
				return Lease{}, fmt.Errorf("%w: renewal does not extend expiration", ErrInvalidLease)
			}
		} else {
			// A different replica may not begin until the previous holder's
			// half-open interval has ended. Equality is safe.
			if start < prev.Expiration {
				return Lease{}, ErrLeaseOverlap
			}
		}
	}

	lease := newLease
	r.snapshot.Lease = &lease
	if lease.Epoch > r.maxEpoch {
		r.maxEpoch = lease.Epoch
	}
	return lease, nil
}

// RenewLease extends a lease owned by replica. now is the start of the renewed
// interval. The new expiration must be strictly later than the old expiration,
// so a renewal never shortens a lease.
func (e *Engine) RenewLease(id RangeID, replica ReplicaID, now, expiration Timestamp) (Lease, error) {
	if now < 0 || expiration < 0 {
		return Lease{}, ErrInvalidTimestamp
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return Lease{}, err
	}
	if err := e.requireReplicaLocked(r, replica); err != nil {
		return Lease{}, err
	}
	prev := r.snapshot.Lease
	if prev == nil {
		return Lease{}, ErrNoLeaseholder
	}
	if prev.Holder != replica {
		return Lease{}, ErrNotLeaseholder
	}
	if now < prev.Start {
		return Lease{}, fmt.Errorf("%w: renewal starts before lease start", ErrInvalidLease)
	}
	if expiration <= prev.Expiration {
		return Lease{}, fmt.Errorf("%w: renewal does not extend expiration", ErrInvalidLease)
	}
	if expiration <= now {
		return Lease{}, fmt.Errorf("%w: expiration must be after start", ErrInvalidLease)
	}

	lease := *prev
	lease.Start = now
	lease.Expiration = expiration
	if lease.Type == EpochBased {
		if lease.Epoch == ^uint64(0) {
			return Lease{}, fmt.Errorf("%w: epoch exhausted", ErrLeaseOverlap)
		}
		lease.Epoch++
	}
	r.snapshot.Lease = &lease
	if lease.Epoch > r.maxEpoch {
		r.maxEpoch = lease.Epoch
	}
	return lease, nil
}

// TransferLease performs a synchronous, fenced handoff from the current holder
// to another replica. The handoff time at becomes the old lease's exclusive
// end and the new lease's inclusive start, so the two records cannot overlap.
//
// The engine mutex is the write fence: a transfer cannot observe an
// uncommitted write, and writers cannot enter while the transfer changes the
// lease. In a Raft-backed implementation the same method would additionally
// wait for the durable log/closed-fence confirmation before installing the new
// lease.
func (e *Engine) TransferLease(id RangeID, from, to ReplicaID, at, expiration Timestamp) (Lease, error) {
	if at < 0 || expiration < 0 {
		return Lease{}, ErrInvalidTimestamp
	}
	if from == "" || to == "" {
		return Lease{}, fmt.Errorf("%w: empty transfer endpoint", ErrInvalidLease)
	}
	if expiration <= at {
		return Lease{}, fmt.Errorf("%w: expiration must be after handoff", ErrInvalidLease)
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		return Lease{}, err
	}
	if err := e.requireReplicaLocked(r, to); err != nil {
		return Lease{}, err
	}
	prev := r.snapshot.Lease
	if prev == nil {
		return Lease{}, ErrNoLeaseholder
	}
	if prev.Holder != from {
		return Lease{}, ErrLeaseNotHeld
	}
	if at < prev.Start {
		return Lease{}, fmt.Errorf("%w: handoff precedes current lease", ErrInvalidLease)
	}
	if at < r.snapshot.ClosedTS {
		return Lease{}, fmt.Errorf("%w: handoff %d precedes closed timestamp %d", ErrInvalidLease, at, r.snapshot.ClosedTS)
	}

	if from == to {
		lease := *prev
		lease.Start = at
		lease.Expiration = expiration
		if lease.Type == EpochBased {
			if lease.Epoch == ^uint64(0) {
				return Lease{}, fmt.Errorf("%w: epoch exhausted", ErrLeaseOverlap)
			}
			lease.Epoch++
		}
		r.snapshot.Lease = &lease
		if lease.Epoch > r.maxEpoch {
			r.maxEpoch = lease.Epoch
		}
		return lease, nil
	}

	// If at lies inside the old interval, truncate the old record at the
	// handoff. This is the only place expiration is shortened, and it is safe
	// because the old interval is being retired rather than extended.
	old := *prev
	if at < old.Expiration {
		old.Expiration = at
	}
	// The old record must now end no later than the new start.
	if old.Expiration > at {
		return Lease{}, fmt.Errorf("%w: handoff leaves an overlapping interval", ErrLeaseOverlap)
	}

	next := Lease{
		Holder:     to,
		Start:      at,
		Expiration: expiration,
		Type:       prev.Type,
		Epoch:      prev.Epoch,
	}
	if next.Type == EpochBased {
		if next.Epoch == ^uint64(0) {
			return Lease{}, fmt.Errorf("%w: epoch exhausted", ErrLeaseOverlap)
		}
		next.Epoch++
	}
	r.snapshot.Lease = &next
	if next.Epoch > r.maxEpoch {
		r.maxEpoch = next.Epoch
	}
	return next, nil
}

// TakeoverLease acquires a lease only after the current lease has expired.
// now must be at or after the current Expiration; equality is allowed because
// lease intervals are half-open.
func (e *Engine) TakeoverLease(id RangeID, replica ReplicaID, now, expiration Timestamp) (Lease, error) {
	if now < 0 || expiration < 0 {
		return Lease{}, ErrInvalidTimestamp
	}
	if expiration <= now {
		return Lease{}, fmt.Errorf("%w: expiration must be after start", ErrInvalidLease)
	}

	e.mu.Lock()
	r, _, err := e.requireRangeLocked(id)
	if err != nil {
		e.mu.Unlock()
		return Lease{}, err
	}
	if r.snapshot.Lease != nil && now < r.snapshot.Lease.Expiration {
		e.mu.Unlock()
		return Lease{}, ErrLeaseOverlap
	}
	e.mu.Unlock()
	return e.AcquireLease(id, replica, now, expiration)
}

// ensureActiveLeaseLocked requires replica to own a lease containing ts.
func (e *Engine) ensureActiveLeaseLocked(r *rangeState, replica ReplicaID, ts Timestamp) error {
	lease := r.snapshot.Lease
	if lease == nil {
		return ErrNoLeaseholder
	}
	if lease.Holder != replica {
		return ErrNotLeaseholder
	}
	if !lease.Contains(ts) {
		return ErrLeaseExpired
	}
	return nil
}
