package lockmgr

// request is one lock acquisition attempt on one key. A granted request is
// either a normal entry in keyState.granted or, for an upgrade, the original
// Shared grant (request.base) whose mode is mutated to Exclusive when the
// upgrade is admitted.
type request struct {
	key  string
	txn  *Txn
	mode Mode

	// upgrade marks an S -> X conversion. Its base is the transaction's
	// existing Shared grant on the same key.
	upgrade bool
	base    *request

	// wake is closed exactly once when the request becomes granted or is
	// aborted. The waiting Lock call selects on it.
	wake chan struct{}

	granted bool
	aborted bool
	err     error

	// upgraded is set on the base grant once an upgrade converts it to X.
	upgraded bool
}

// keyState is the per-key lock table: granted holders plus the FIFO wait
// queue. Upgrade requests are inserted at the queue head so an in-flight
// upgrade precedes every request arriving afterwards.
type keyState struct {
	key     string
	granted []*request
	queue   []*request
}

func (m *Manager) keyStateLocked(key string) *keyState {
	ks := m.keys[key]
	if ks == nil {
		ks = &keyState{key: key}
		m.keys[key] = ks
	}
	return ks
}

// enqueueLocked appends a normal request at the tail (strict FIFO) and places
// an upgrade request at the head, giving S -> X upgrades priority over new
// Exclusive requests that arrive later.
func (m *Manager) enqueueLocked(ks *keyState, req *request) {
	if req.upgrade {
		ks.queue = append([]*request{req}, ks.queue...)
		return
	}
	ks.queue = append(ks.queue, req)
}

// modesCompatible reports whether two lock modes may be held together. Only
// Shared with Shared is compatible.
func modesCompatible(a, b Mode) bool {
	return a == Shared && b == Shared
}

// conflictingHolders returns the currently granted requests that conflict
// with req. The upgrading transaction's own base Shared grant is excluded
// because the upgrade converts that very grant to Exclusive.
func conflictingHolders(ks *keyState, req *request) []*request {
	var conflicts []*request
	for _, grant := range ks.granted {
		if req.upgrade && grant == req.base {
			continue
		}
		if grant.txn == req.txn {
			continue
		}
		if !modesCompatible(req.mode, grant.mode) {
			conflicts = append(conflicts, grant)
		}
	}
	return conflicts
}

// grantLocked marks req granted, installs it in the granted set (or converts
// its upgrade base), and signals the waiter. The caller holds m.mu.
func (m *Manager) grantLocked(ks *keyState, req *request) {
	req.granted = true
	if req.upgrade {
		req.base.mode = Exclusive
		req.base.upgraded = true
		m.stats.UpgradesGranted++
	} else {
		ks.granted = append(ks.granted, req)
		req.txn.held[req.key] = req
	}
	close(req.wake)
}

// pumpLocked admits a compatible prefix of the queue from the head:
//
//   - a run of consecutive Shared requests that are compatible with the
//     current grants and each other is granted together (all compatible S
//     locks are woken in one wave);
//   - a single grantable Exclusive request (including an admitted upgrade)
//     is granted alone and the scan stops, because X conflicts with every
//     following request;
//   - the first request that cannot be granted stops the scan to preserve
//     FIFO ordering (no bypass / no lost wakeup).
//
// Stale terminal entries are removed defensively. The caller holds m.mu.
func (m *Manager) pumpLocked(ks *keyState) {
	queue := ks.queue
	for len(queue) > 0 {
		req := queue[0]
		if req.granted || req.aborted {
			ks.queue = queue[1:]
			queue = ks.queue
			continue
		}
		if len(conflictingHolders(ks, req)) > 0 {
			return
		}
		ks.queue = queue[1:]
		queue = ks.queue
		m.grantLocked(ks, req)
		if req.mode == Exclusive {
			return
		}
	}
}

// scheduleKeyLocked advances scheduling for one key until its queue is
// stable. Each round first grants a compatible prefix via pumpLocked, then
// enforces the active timestamp protocol on EVERY queued request against its
// CURRENT granted conflicts.
//
// Re-evaluating already-queued requests is required for the deadlock-free
// guarantee: a holder can upgrade S -> X (or a pump wave can admit a new
// holder) after a request was enqueued. If the protocol were only checked
// at enqueue time, a young waiter could later find itself blocked on an
// older holder, recreating exactly the wait cycle Wait-Die/Wound-Wait is
// meant to eliminate. Protocol actions mutate state and scheduling is
// restarted until no action remains. The caller holds m.mu.
func (m *Manager) scheduleKeyLocked(ks *keyState) {
	for {
		m.pumpLocked(ks)

		acted := false
		// After the prefix pump, a non-empty queue head is the FIFO
		// frontier: it is the first request that could not be granted, and
		// its current conflicting holders block the whole queue behind it.
		// Those frontier blockers belong to the effective wait set of every
		// queued request (Strict FIFO admission), so the timestamp protocol
		// is enforced against their union with each request's own direct
		// conflicts. This closes cycles that run through queue precedence
		// (a young tail blocked behind an old head).
		var frontierBlockers []*request
		if len(ks.queue) > 0 {
			frontierBlockers = conflictingHolders(ks, ks.queue[0])
		}

		for _, req := range ks.queue {
			if req.granted || req.aborted {
				continue
			}
			conflicts := conflictingHolders(ks, req)
			conflicts = append(conflicts, frontierBlockers...)
			if len(conflicts) == 0 {
				continue
			}

			switch m.policy {
			case WaitDie:
				// A young queued request facing any older holder dies now,
				// even if the conflict arose after enqueue (e.g. via upgrade).
				for _, holder := range conflicts {
					if holder.txn.ts < req.txn.ts {
						m.abortTxnLocked(req.txn, AbortDie, req.key)
						acted = true
						break
					}
				}

			case WoundWait:
				var olderHolders []*request
				var youngerHolders []*request
				for _, holder := range conflicts {
					if holder.txn.ts < req.txn.ts {
						olderHolders = append(olderHolders, holder)
					} else {
						youngerHolders = append(youngerHolders, holder)
					}
				}
				if len(olderHolders) == 0 {
					// This requester is older than every conflicting holder:
					// preempt all of them.
					for _, holder := range youngerHolders {
						m.abortTxnLocked(holder.txn, AbortWound, req.key)
					}
					acted = true
				}
				// If an older holder exists this (younger) requester waits.
			}

			if acted {
				break
			}
		}

		if !acted {
			m.gcKeyLocked(ks)
			return
		}
	}
}

// removeQueueRequestLocked removes target from ks.queue by pointer identity.
// The caller holds m.mu.
func (m *Manager) removeQueueRequestLocked(ks *keyState, target *request) {
	queue := ks.queue
	for index, candidate := range queue {
		if candidate == target {
			ks.queue = append(queue[:index], queue[index+1:]...)
			return
		}
	}
}

// removeGrantedLocked removes target from ks.granted by pointer identity.
// The caller holds m.mu.
func (m *Manager) removeGrantedLocked(ks *keyState, target *request) {
	granted := ks.granted
	for index, candidate := range granted {
		if candidate == target {
			ks.granted = append(granted[:index], granted[index+1:]...)
			return
		}
	}
}

// gcKeyLocked drops empty key state so Snapshot and the internal map do not
// accumulate dead keys. The caller holds m.mu.
func (m *Manager) gcKeyLocked(ks *keyState) {
	if len(ks.granted) == 0 && len(ks.queue) == 0 {
		if current := m.keys[ks.key]; current == ks {
			delete(m.keys, ks.key)
		}
	}
}

// abortTxnLocked terminates txn with reason and removes every trace of it:
// its outstanding queue request (if any) is aborted and signalled, and all of
// its granted locks across every key are removed. Affected keys are pumped so
// compatible waiters are woken precisely. Returns the AbortError stored on
// the transaction. The caller holds m.mu.
func (m *Manager) abortTxnLocked(txn *Txn, reason AbortReason, triggerKey string) *AbortError {
	if txn.state != StateActive {
		if abortErr, ok := txn.cause.(*AbortError); ok {
			return abortErr
		}
		return nil
	}

	abortErr := &AbortError{
		TxnID:     txn.id,
		Timestamp: txn.ts,
		Reason:    reason,
		Policy:    m.policy,
		Key:       triggerKey,
	}
	txn.state = StateAborted
	txn.reason = reason
	txn.cause = abortErr

	switch reason {
	case AbortDie:
		m.stats.Dies++
	case AbortWound:
		m.stats.Wounds++
	case AbortUser:
		m.stats.UserAborts++
	}

	affected := make(map[*keyState]struct{})

	// Remove and signal the one outstanding Lock call of this transaction
	// (a Txn is used by a single goroutine, so at most one pending request).
	if txn.pending != nil {
		pending := txn.pending
		if ks := m.keys[pending.key]; ks != nil {
			m.removeQueueRequestLocked(ks, pending)
			affected[ks] = struct{}{}
		}
		if !pending.granted && !pending.aborted {
			pending.aborted = true
			pending.err = abortErr
			close(pending.wake)
		}
		txn.pending = nil
	}

	// Strip all granted locks (Strict 2PL: normally released only at
	// Commit/Abort; a protocol abort performs the same full cleanup).
	for key, grant := range txn.held {
		if ks := m.keys[key]; ks != nil {
			m.removeGrantedLocked(ks, grant)
			affected[ks] = struct{}{}
		}
		delete(txn.held, key)
	}

	for ks := range affected {
		m.scheduleKeyLocked(ks)
	}
	return abortErr
}

// releaseHeldLocked removes all granted locks of txn without changing its
// state; Commit uses it and then pumps the affected keys. The caller holds
// m.mu.
func (m *Manager) releaseHeldLocked(txn *Txn) []*keyState {
	affected := make(map[*keyState]struct{})
	for key, grant := range txn.held {
		if ks := m.keys[key]; ks != nil {
			m.removeGrantedLocked(ks, grant)
			affected[ks] = struct{}{}
		}
		delete(txn.held, key)
	}
	result := make([]*keyState, 0, len(affected))
	for ks := range affected {
		result = append(result, ks)
	}
	return result
}
