package txnstore

import (
	"context"
)

// Put stages a write by attaching an intent owned by the transaction. A
// foreign intent on the same key goes through the same priority-based Push
// arbitration as reads. The intent's timestamp follows the transaction's
// current provisional write timestamp, so timestamp pushes are honored on
// commit without rewriting intents.
func (t *Transaction) Put(ctx context.Context, key string, value []byte) error {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	for {
		if err := t.checkActiveLocked(); err != nil {
			return err
		}

		if existing, ok := e.intents[key]; ok && existing.TxnID != t.id {
			owner := e.txns[existing.TxnID]
			if owner == nil {
				delete(e.intents, key)
				continue
			}
			if err := e.arbitrateLocked(ctx, t, owner, key); err != nil {
				return err
			}
			continue
		}

		// A committed version newer than the provisional write timestamp
		// means the write lost the race and needs a refresh/retry.
		versions := e.versions[key]
		if len(versions) > 0 {
			latest := versions[len(versions)-1]
			if latest.ts.Compare(t.writeTS) > 0 {
				return ErrWriteTooOld
			}
		}

		e.intents[key] = &Intent{
			Key:   key,
			TxnID: t.id,
			Value: append([]byte(nil), value...),
			TS:    t.writeTS,
		}
		return nil
	}
}

// EnterStaging moves the record from PENDING to STAGING. A staging record
// is immune to timestamp pushes: a conflicting higher-priority pusher must
// abort it instead.
func (t *Transaction) EnterStaging() error {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	if err := t.checkActiveLocked(); err != nil {
		return err
	}
	if t.status != PENDING {
		return nil
	}
	t.status = STAGING
	e.wakeAllLocked()
	return nil
}

// Commit finalizes the transaction. With AsyncCleanup enabled the record
// becomes COMMITTED and its intents remain visible to readers, which
// resolve them on demand at the final commit timestamp; a background
// goroutine performs the sweeping cleanup. With it disabled, intents are
// materialized and removed synchronously.
func (t *Transaction) Commit() error {
	e := t.engine
	e.mu.Lock()
	if err := t.checkActiveLocked(); err != nil {
		e.mu.Unlock()
		return err
	}

	for key, intent := range e.intents {
		if intent.TxnID != t.id {
			continue
		}
		versions := e.versions[key]
		if len(versions) > 0 && versions[len(versions)-1].ts.Compare(t.writeTS) > 0 {
			e.mu.Unlock()
			return ErrWriteTooOld
		}
	}

	t.status = COMMITTED
	async := e.async
	if !async {
		e.resolveIntentsLocked()
	}
	e.wakeAllLocked()
	e.mu.Unlock()

	if async {
		go e.ResolveIntents()
	}
	return nil
}

// Abort marks the transaction ABORTED and drops all of its intents,
// waking every transaction blocked on them.
func (t *Transaction) Abort() error {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	if t.status == COMMITTED {
		return ErrTxnCommitted
	}
	if t.status == ABORTED {
		return nil
	}
	e.abortLocked(t, ErrTxnAborted)
	e.wakeAllLocked()
	return nil
}
