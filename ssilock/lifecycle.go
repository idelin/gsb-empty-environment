package ssilock

import "fmt"

// Commit finalizes an active transaction. Before stamping the commit, the
// danger predicate is re-evaluated on the committing transaction so a pivot
// that only becomes dangerous at commit time is still caught (this is the
// PostgreSQL "T3 commits first" arbitration path).
//
// Committed SIREAD locks are deliberately retained: they stay reachable until
// the SxactGlobalXmin watermark proves every transaction that was concurrent
// with this one has finished.
func (e *Engine) Commit(t *Transaction) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if t.status == StatusAborted {
		if t.serialErr != nil {
			return t.serialErr
		}
		return fmt.Errorf("ssilock: transaction %d already aborted", t.ID)
	}
	if t.status == StatusCommitted {
		return fmt.Errorf("ssilock: transaction %d already committed", t.ID)
	}
	if t.serialErr != nil {
		// Doomed by an earlier conflict check; make the abort definitive.
		e.abortInternalLocked(t)
		return t.serialErr
	}
	// Pre-commit check: the committing txn may itself be the pivot T2.
	e.checkDangerLocked(t)
	if t.status != StatusActive {
		return t.serialErr
	}
	t.status = StatusCommitted
	e.nextSeq++
	t.endSeq = e.nextSeq
	e.recomputeXminLocked()
	e.gcLocked()
	e.cv.Broadcast()
	return nil
}

// Abort rolls back an active transaction (or finalizes an internally aborted
// one). Its three-level SIREAD locks and all in/out rw edges are removed
// immediately, so no other running transaction can observe stale conflicts.
func (e *Engine) Abort(t *Transaction) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if t.status == StatusCommitted {
		return fmt.Errorf("ssilock: transaction %d already committed", t.ID)
	}
	if t.status == StatusAborted {
		return nil // idempotent
	}
	t.status = StatusAborted
	e.nextSeq++
	t.endSeq = e.nextSeq
	e.removeAllLocksLocked(t)
	e.removeAllEdgesLocked(t)
	e.recomputeXminLocked()
	e.gcLocked()
	e.cv.Broadcast()
	return nil
}

// gcLocked implements ClearOldPredicateLocks. A finished (committed or
// aborted) transaction may be discarded together with every lock and edge it
// owns once endSeq < SxactGlobalXmin (the beginSeq of the oldest active
// transaction): by construction no still-active transaction was concurrent
// with it, so its retained predicate locks can no longer participate in any
// rw-antidependency check. When no active transaction exists the watermark is
// pushed past every allocated sequence and everything is reclaimed.
func (e *Engine) gcLocked() {
	for id, t := range e.txns {
		if t.status == StatusActive {
			continue
		}
		// commitSeq < oldestActiveXmin is the exact PostgreSQL condition.
		if t.endSeq >= e.xmin {
			continue
		}
		e.removeAllLocksLocked(t)
		e.removeAllEdgesLocked(t)
		delete(e.txns, id)
	}
}

// BeginReadOnlyDeferrable implements the READ ONLY DEFERRABLE safe-snapshot
// protocol.
//
// The transaction takes a snapshot and then waits while any read-write
// SERIALIZABLE transaction that could become an rw-conflict pivot is active.
// Whenever such a transaction finishes while the waiter holds a snapshot, the
// snapshot is discarded and a fresh one taken (re-take loop). When no
// eligible read-write transaction is active, the snapshot is provably safe:
// the returned transaction is marked SAFE_SNAPSHOT, never allocates a SIREAD
// lock and can never receive an rw edge, hence can never be serialized
// aborted.
func (e *Engine) BeginReadOnlyDeferrable() *Transaction {
	e.mu.Lock()
	defer e.mu.Unlock()

	var attempts uint64
	for {
		attempts++
		t := e.newTransactionLocked(true)
		if !e.activeReadWriteTxnLocked(t.ID) {
			t.safeSnapshot = true
			t.deferrableAttempts = attempts
			return t
		}
		// Snapshot is potentially unsafe: discard it (it has taken no locks)
		// and block until the landscape changes, then re-take.
		e.discardSnapshotLocked(t)
		for e.activeReadWriteTxnLocked(0) {
			e.cv.Wait()
		}
	}
}

// activeReadWriteTxnLocked reports whether any read-write SERIALIZABLE
// transaction other than excludeID is currently active. Only read-write
// transactions can be the pivot of an rw-antidependency structure.
func (e *Engine) activeReadWriteTxnLocked(excludeID uint64) bool {
	for _, t := range e.txns {
		if t.status == StatusActive && !t.readOnly && t.ID != excludeID {
			return true
		}
	}
	return false
}

// discardSnapshotLocked removes an unused snapshot transaction (read-only
// snapshots never own SIREAD locks, so only the bookkeeping entry goes).
func (e *Engine) discardSnapshotLocked(t *Transaction) {
	t.status = StatusAborted
	e.nextSeq++
	t.endSeq = e.nextSeq
	e.removeAllEdgesLocked(t)
	delete(e.txns, t.ID)
	e.recomputeXminLocked()
	e.gcLocked()
}
