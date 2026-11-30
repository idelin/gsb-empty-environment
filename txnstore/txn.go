package txnstore

import (
	"context"
	"sync"

	"prescreen.local/ps-3799ff84aa/hlc"
)

// Transaction is an in-flight read-write or read-only transaction.
type Transaction struct {
	engine   *Engine
	id       TxnID
	node     NodeID
	status   TxnStatus
	readTS   hlc.Timestamp
	writeTS  hlc.Timestamp
	origTS   hlc.Timestamp
	priority int32
	readSet  map[string]struct{}
	abortErr error
	cond     *sync.Cond
}

// ID returns the transaction identifier.
func (t *Transaction) ID() TxnID { return t.id }

// Node returns the coordinator node identifier.
func (t *Transaction) Node() NodeID { return t.node }

// Priority returns the transaction priority.
func (t *Transaction) Priority() int32 { return t.priority }

// ReadTS returns the current snapshot read timestamp.
func (t *Transaction) ReadTS() hlc.Timestamp {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.readTS
}

// WriteTS returns the current provisional write timestamp.
func (t *Transaction) WriteTS() hlc.Timestamp {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.writeTS
}

// Status returns the current record status.
func (t *Transaction) Status() TxnStatus {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.status
}

// Record returns a snapshot of the authoritative transaction record.
func (t *Transaction) Record() TxnRecord {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.engine.recordLocked(t)
}

// AbortErr returns the error that caused an abort, if any.
func (t *Transaction) AbortErr() error {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.abortErr
}

func (t *Transaction) checkActiveLocked() error {
	switch t.status {
	case ABORTED:
		if t.abortErr != nil {
			return t.abortErr
		}
		return ErrTxnAborted
	case COMMITTED:
		return ErrTxnCommitted
	default:
		return nil
	}
}

// maxTS is the upper bound of the uncertainty interval: origTS+maxOffset.
func (t *Transaction) maxTSLocked() hlc.Timestamp {
	return t.origTS.AddWall(t.engine.maxOffset)
}

// Get reads key at the transaction's snapshot timestamp. It resolves
// finalized intents, arbitrates pending intents, and performs uncertainty
// refresh against cross-node versions.
func (t *Transaction) Get(ctx context.Context, key string) ([]byte, error) {
	e := t.engine
	e.mu.Lock()
	defer e.mu.Unlock()

	for {
		if err := t.checkActiveLocked(); err != nil {
			return nil, err
		}

		// Read-your-own-writes: an intent owned by this txn is visible.
		if intent, ok := e.intents[key]; ok && intent.TxnID == t.id {
			return append([]byte(nil), intent.Value...), nil
		}

		// A foreign intent needs status resolution or conflict arbitration.
		if intent, ok := e.intents[key]; ok {
			if err := e.resolveIntentLocked(ctx, t, key, intent); err != nil {
				return nil, err
			}
			continue
		}

		// A foreign committed version inside the uncertainty interval
		// forces a timestamp bump and a read-refresh check.
		if ver, found := e.uncertainVersionLocked(t, key); found {
			if err := t.refreshReadTSLocked(ver.ts, key); err != nil {
				return nil, err
			}
			continue
		}

		value, ok := e.visibleValueLocked(t, key)
		if ok {
			t.readSet[key] = struct{}{}
			return value, nil
		}
		t.readSet[key] = struct{}{}
		return nil, nil
	}
}

// visibleValueLocked returns the newest committed version at or below the
// read timestamp.
func (e *Engine) visibleValueLocked(txn *Transaction, key string) ([]byte, bool) {
	versions := e.versions[key]
	for i := len(versions) - 1; i >= 0; i-- {
		v := versions[i]
		if v.ts.Compare(txn.readTS) <= 0 {
			return append([]byte(nil), v.value...), true
		}
	}
	return nil, false
}

// uncertainVersionLocked looks for a committed version from another node in
// the open interval (readTS, maxTS]. Same-node versions are excluded:
// clocks on the coordinator node are causally ordered and cannot be
// uncertain.
func (e *Engine) uncertainVersionLocked(txn *Transaction, key string) (mvccVersion, bool) {
	upper := txn.maxTSLocked()
	for _, v := range e.versions[key] {
		if v.origin != txn.node &&
			v.ts.Compare(txn.readTS) > 0 &&
			v.ts.Compare(upper) <= 0 {
			return v, true
		}
	}
	return mvccVersion{}, false
}

// refreshReadTSLocked pushes the read (and, for read-write txns, write)
// timestamp to verTS and validates that nothing previously read picked up
// a new committed write in (oldReadTS, newReadTS]. The triggering key is
// excluded because it will be re-evaluated by the caller's retry loop.
func (t *Transaction) refreshReadTSLocked(verTS hlc.Timestamp, triggerKey string) error {
	e := t.engine
	oldReadTS := t.readTS

	for key := range t.readSet {
		if key == triggerKey {
			continue
		}
		for _, v := range e.versions[key] {
			if v.ts.Compare(oldReadTS) > 0 && v.ts.Compare(verTS) <= 0 {
				return ErrReadWithinUncertaintyRetry
			}
		}
	}

	t.readTS = verTS
	if verTS.Compare(t.writeTS) > 0 {
		t.writeTS = verTS
	}
	return nil
}

// resolveIntentLocked applies intent status resolution on behalf of reader:
// committed intents are materialized and (eventually) cleaned up, aborted
// intents are dropped, and pending/staging intents trigger Push arbitration.
func (e *Engine) resolveIntentLocked(ctx context.Context, reader *Transaction, key string, intent *Intent) error {
	owner := e.txns[intent.TxnID]
	if owner == nil {
		delete(e.intents, key)
		return nil
	}

	switch owner.status {
	case COMMITTED:
		e.materializeLocked(owner, key, intent.Value)
		delete(e.intents, key)
		e.wakeAllLocked()
		return nil
	case ABORTED:
		delete(e.intents, key)
		e.wakeAllLocked()
		return nil
	case PENDING, STAGING:
		return e.arbitrateLocked(ctx, reader, owner, key)
	default:
		return ErrTxnAborted
	}
}
