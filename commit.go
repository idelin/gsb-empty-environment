package ssi

import "fmt"

// Commit validates MVCC write-write conflicts and SSI dangerous structures,
// then publishes all writes as one atomic commit sequence.
func (t *Tx) Commit() error {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	if e.closed {
		return ErrClosed
	}
	if err := t.checkActiveLocked(); err != nil {
		return err
	}

	// First-committer-wins: a committed version newer than this snapshot means
	// another transaction committed a conflicting write first.
	for key := range t.changes {
		chain := e.versions[key]
		if len(chain) > 0 && chain[0].commitSeq > t.snapshot {
			conflict := newWriteConflict(t.id, key)
			e.abortForErrorLocked(t, conflict)
			return conflict
		}
	}

	// A transaction reaching commit as T1 or T2 of an unsafe structure is
	// aborted at its commit point. The T3/sink commit is allowed to publish
	// and the post-commit resolver breaks any still-active chain.
	if conflict := e.commitSSIConflictLocked(t); conflict != nil {
		e.abortForErrorLocked(t, conflict)
		return conflict
	}

	e.commitSeq++
	t.commitSeq = e.commitSeq
	t.state = StatusCommitted

	for keyText, change := range t.changes {
		newVersion := &version{
			txID:      t.id,
			commitSeq: t.commitSeq,
			value:     cloneBytes(change.value),
			deleted:   change.deleted,
		}
		e.versions[keyText] = append([]*version{newVersion}, e.versions[keyText]...)

		writers := e.pendingWrites[keyText]
		delete(writers, t.id)
		if len(writers) == 0 {
			delete(e.pendingWrites, keyText)
		}
	}

	delete(e.active, t.id)
	e.gcLocked()

	// The committing transaction can be T3 in a chain completed by this commit.
	// Resolve it now so the still-active T1/T2 is aborted without waiting for
	// another operation.
	e.resolveDangerousStructuresLocked()
	return nil
}

// Rollback discards the transaction's private writes and releases its SIREAD
// predicates and conflict edges. It is idempotent after an SSI/MVCC abort.
func (t *Tx) Rollback() error {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	switch t.state {
	case StatusActive:
		t.state = StatusRolledBack
		delete(e.active, t.id)
		e.cleanupTransactionGraphLocked(t.id)
		e.gcLocked()
		return nil
	case StatusAborted, StatusRolledBack:
		return nil
	case StatusCommitted:
		return fmt.Errorf("%w: transaction %d", ErrTxDone, t.id)
	default:
		return fmt.Errorf("%w: transaction %d", ErrTxDone, t.id)
	}
}

func (e *Engine) abortForErrorLocked(tx *Tx, conflict *ConflictError) {
	tx.state = StatusAborted
	tx.abortReason = conflict.Reason
	delete(e.active, tx.id)
	e.cleanupTransactionGraphLocked(tx.id)
	e.gcLocked()
}
