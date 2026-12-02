package mvto

// Transaction is a logical transaction with a fixed timestamp.
type Transaction struct {
	db       *DB
	id       TransactionID
	ts       Timestamp
	readOnly bool

	state    Status
	abortErr error

	// writes contains at most one pending version per key. reads tracks
	// versions read by this transaction so its RTS contributions can be
	// withdrawn if it aborts.
	writes map[string]*version
	reads  map[*version]struct{}
}

// ID returns the transaction identifier.
func (t *Transaction) ID() TransactionID {
	return t.id
}

// Timestamp returns the fixed transaction timestamp.
func (t *Transaction) Timestamp() Timestamp {
	return t.ts
}

// ReadOnly reports whether the transaction was declared read-only.
func (t *Transaction) ReadOnly() bool {
	return t.readOnly
}

// Status returns the current lifecycle state.
func (t *Transaction) Status() Status {
	t.db.mu.Lock()
	defer t.db.mu.Unlock()
	return t.state
}

// Read returns the visible value for key.
//
// It waits for an uncommitted writer instead of returning that writer's value.
// A read-only transaction is never aborted by MVTO conflict handling.
func (t *Transaction) Read(key string) (any, error) {
	result, err := t.ReadWithInfo(key)
	if err != nil {
		return nil, err
	}
	return result.Value, nil
}

// ReadWithInfo is like Read but also reports which version supplied the value.
// It is useful for auditing and serialization-graph checks.
func (t *Transaction) ReadWithInfo(key string) (ReadResult, error) {
	for {
		t.db.mu.Lock()
		if err := t.checkActiveLocked(); err != nil {
			t.db.mu.Unlock()
			return ReadResult{}, err
		}

		it := t.db.items[key]
		if it == nil || len(it.versions) == 0 {
			t.db.mu.Unlock()
			return ReadResult{}, ErrNotFound
		}
		i := it.visibleIndex(t.ts)
		if i < 0 {
			t.db.mu.Unlock()
			return ReadResult{}, ErrNotFound
		}
		v := it.versions[i]

		// Register the read before any wait. This prevents a writer whose
		// timestamp falls between V.WTS and TS(T) from inserting a version
		// that T has already logically passed over.
		v.addReader(t)
		if t.reads == nil {
			t.reads = make(map[*version]struct{})
		}
		t.reads[v] = struct{}{}

		writer := v.writer
		if v.committed || writer == t || writer.state == StatusCommitted {
			if writer.state == StatusCommitted {
				v.committed = true
			}
			t.db.stats.reads++
			result := ReadResult{
				Key:       key,
				Value:     v.value,
				Version:   v.wts,
				Writer:    v.writer.id,
				Committed: v.committed,
				RTS:       v.rts,
			}
			t.db.mu.Unlock()
			return result, nil
		}

		if writer.state == StatusAborted {
			// An aborted writer's versions are normally removed in the
			// same critical section. If an inconsistent entry is observed,
			// discard it and retry from the preceding version.
			it.remove(v)
			if len(it.versions) == 0 {
				delete(t.db.items, key)
			}
			if _, ok := t.reads[v]; ok {
				delete(t.reads, v)
				v.removeReader(t)
			}
			t.db.mu.Unlock()
			continue
		}

		if t.db.wouldCycleLocked(t, writer) {
			t.db.stats.deadlocks++
			if !t.readOnly {
				t.db.abortLocked(t, ErrDeadlock)
				err := t.abortErr
				t.db.mu.Unlock()
				return ReadResult{}, err
			}
			// A read-only transaction has no outgoing versions, so it
			// cannot close a genuine cycle. As a defensive rule, break the
			// cycle at the writable blocker instead of aborting the reader.
			if writer.readOnly {
				// This state is unreachable under the version invariant.
				// Return an error rather than violating no-abort reads.
				t.db.mu.Unlock()
				return ReadResult{}, ErrDeadlock
			}
			t.db.abortLocked(writer, ErrDeadlock)
			t.db.mu.Unlock()
			continue
		}

		t.db.waitFor[t] = writer
		t.state = StatusWaiting
		t.db.stats.readWaits++
		t.db.cond.Wait()

		if current, ok := t.db.waitFor[t]; ok && current == writer {
			delete(t.db.waitFor, t)
		}
		if t.state == StatusAborted {
			err := t.abortErr
			t.db.mu.Unlock()
			return ReadResult{}, err
		}
		t.state = StatusActive
		t.db.mu.Unlock()
	}
}

// Write installs value for key at the transaction's timestamp, or overwrites
// the transaction's existing pending version for key.
//
// The write is rejected with ErrConflict if any version satisfies
// WTS <= TS(T) < RTS. A rejected write aborts the transaction.
func (t *Transaction) Write(key string, value any) error {
	t.db.mu.Lock()
	defer t.db.mu.Unlock()

	if t.readOnly {
		return ErrReadOnly
	}
	if err := t.checkActiveLocked(); err != nil {
		return err
	}

	if existing := t.writes[key]; existing != nil {
		existing.value = value
		t.db.stats.writes++
		return nil
	}

	it := t.db.items[key]
	if it != nil {
		for _, v := range it.versions {
			if v.wts <= t.ts && t.ts < v.rts {
				t.db.abortLocked(t, ErrConflict)
				return t.abortErr
			}
		}
	} else {
		it = &itemState{}
		t.db.items[key] = it
	}

	v := &version{
		wts:    t.ts,
		value:  value,
		writer: t,
	}
	it.insert(v)
	if t.writes == nil {
		t.writes = make(map[string]*version)
	}
	t.writes[key] = v
	t.db.stats.writes++
	return nil
}

// Commit atomically publishes all versions written by t and wakes its waiters.
func (t *Transaction) Commit() error {
	t.db.mu.Lock()
	defer t.db.mu.Unlock()

	switch t.state {
	case StatusCommitted:
		return ErrTxDone
	case StatusAborted:
		return t.abortErr
	case StatusWaiting:
		return ErrBusy
	}

	for _, v := range t.writes {
		v.committed = true
	}
	t.state = StatusCommitted
	t.db.leaveWaitGraphLocked(t)
	delete(t.db.active, t)
	t.db.stats.committed++
	t.db.cond.Broadcast()
	return nil
}

// Abort removes all versions written by t and wakes transactions waiting for
// those versions. Abort is idempotent while the transaction is aborted.
func (t *Transaction) Abort() error {
	t.db.mu.Lock()
	defer t.db.mu.Unlock()

	switch t.state {
	case StatusCommitted:
		return ErrTxDone
	case StatusAborted:
		return nil
	}
	t.db.abortLocked(t, ErrAborted)
	return nil
}

func (t *Transaction) checkActiveLocked() error {
	switch t.state {
	case StatusActive:
		return nil
	case StatusWaiting:
		return ErrBusy
	case StatusAborted:
		return t.abortErr
	case StatusCommitted:
		return ErrTxDone
	default:
		return ErrTxDone
	}
}
