package txengine

import (
	"errors"
	"fmt"
	"sync"
	"time"
)

type txnState uint8

const (
	txnOpen txnState = iota
	txnPrewritten
	txnCommitted
	txnRolledBack
)

type pendingWrite struct {
	kind  OpKind
	value []byte
}

// Txn is a snapshot transaction.  A transaction buffers writes until Prewrite
// or Commit.  Reads never observe uncommitted data from another transaction.
//
// A Txn serializes its own methods.  It is safe to use one Txn from multiple
// goroutines, although read/write ordering is then caller-defined.
type Txn struct {
	mu sync.Mutex

	engine  *Engine
	startTS uint64

	writes map[string]pendingWrite

	async     bool
	primary   string
	keys      []string
	minCommit map[string]uint64
	state     txnState

	commitTS uint64
}

// StartTS returns the transaction's snapshot timestamp.
func (t *Txn) StartTS() uint64 { return t.startTS }

// CommitTS returns the effective commit timestamp after Commit or lock
// resolution.  It is zero before a commit decision exists.
func (t *Txn) CommitTS() uint64 {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.commitTS
}

// Primary returns the selected primary key, or an empty string before
// prewrite.
func (t *Txn) Primary() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.primary
}

// PrimaryKey is an alias for Primary.
func (t *Txn) PrimaryKey() string { return t.Primary() }

// AsyncCommit reports whether this transaction uses async commit.
func (t *Txn) AsyncCommit() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.async
}

// SetAsyncCommit selects async commit for this transaction.  It must be called
// before Prewrite.
func (t *Txn) SetAsyncCommit(enabled bool) *Txn {
	t.mu.Lock()
	if t.state == txnOpen {
		t.async = enabled
	}
	t.mu.Unlock()
	return t
}

// UseAsyncCommit is an alias for SetAsyncCommit.
func (t *Txn) UseAsyncCommit(enabled bool) *Txn { return t.SetAsyncCommit(enabled) }

// Set stores a value in the transaction's write buffer.
func (t *Txn) Set(key string, value []byte) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.state != txnOpen {
		return ErrTxnClosed
	}
	t.writes[key] = pendingWrite{kind: OpPut, value: append([]byte(nil), value...)}
	return nil
}

// Put is an alias for Set.
func (t *Txn) Put(key string, value []byte) error { return t.Set(key, value) }

// Delete buffers a tombstone for key.
func (t *Txn) Delete(key string) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.state != txnOpen {
		return ErrTxnClosed
	}
	t.writes[key] = pendingWrite{kind: OpDelete}
	return nil
}

// Get reads from the transaction's snapshot and its own write buffer.
func (t *Txn) Get(key string) ([]byte, bool, error) {
	t.mu.Lock()
	if t.state == txnRolledBack {
		t.mu.Unlock()
		return nil, false, ErrTxnClosed
	}
	if write, ok := t.writes[key]; ok {
		t.mu.Unlock()
		if write.kind == OpDelete {
			return nil, false, nil
		}
		return append([]byte(nil), write.value...), true, nil
	}
	startTS := t.startTS
	t.mu.Unlock()
	return t.engine.getAt(key, startTS, t.startTS)
}

// Keys returns a sorted copy of the transaction's buffered write keys.
func (t *Txn) Keys() []string {
	t.mu.Lock()
	defer t.mu.Unlock()
	if len(t.keys) > 0 {
		return append([]string(nil), t.keys...)
	}
	return sortedKeys(t.writes)
}

// Prewrite writes data versions and locks for every buffered mutation.
//
// With no argument, the lexicographically first key is chosen as primary.  With
// one argument, that key is used and must be part of the write set.  The
// variadic form keeps the common call site concise while allowing an explicit
// primary selection.
func (t *Txn) Prewrite(primary ...string) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.prewriteLocked(primary)
}

// PrewriteAll replaces the buffered writes and prewrites them.  It is a
// convenience entry point for callers that already have a complete write map.
func (t *Txn) PrewriteAll(primary string, writes map[string][]byte) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.state != txnOpen {
		return ErrTxnClosed
	}
	t.writes = make(map[string]pendingWrite, len(writes))
	for key, value := range writes {
		t.writes[key] = pendingWrite{kind: OpPut, value: append([]byte(nil), value...)}
	}
	return t.prewriteLocked([]string{primary})
}

func (t *Txn) prewriteLocked(primaryArg []string) error {
	if len(primaryArg) > 1 {
		return fmt.Errorf("%w: at most one primary key may be specified", ErrInvalidPrimary)
	}
	if t.state == txnPrewritten {
		if len(primaryArg) == 0 || primaryArg[0] == "" || primaryArg[0] == t.primary {
			return nil
		}
		return fmt.Errorf("%w: transaction is already prewritten with primary %q", ErrInvalidPrimary, t.primary)
	}
	if t.state != txnOpen {
		return ErrTxnClosed
	}

	if len(t.writes) == 0 {
		if len(primaryArg) == 1 && primaryArg[0] != "" {
			return fmt.Errorf("%w: empty transaction has no key %q", ErrInvalidPrimary, primaryArg[0])
		}
		t.state = txnPrewritten
		return nil
	}

	keys := sortedKeys(t.writes)
	primary := keys[0]
	if len(primaryArg) == 1 && primaryArg[0] != "" {
		primary = primaryArg[0]
		if _, ok := t.writes[primary]; !ok {
			return fmt.Errorf("%w: %q is not in the write set", ErrInvalidPrimary, primary)
		}
	}

	engine := t.engine
	if err := engine.fault(FaultBeforePrewrite, primary); err != nil {
		return err
	}

	var secondaries []string
	if t.async {
		secondaries = make([]string, 0, len(keys)-1)
		for _, key := range keys {
			if key != primary {
				secondaries = append(secondaries, key)
			}
		}
	}

	// Reserving a TSO tick for every lock makes the async-commit maximum
	// unambiguous and globally unique.  min_commit_ts is always greater than
	// start_ts, so a reader that encounters a complete async transaction never
	// admits it into a snapshot older than the transaction itself.
	for _, key := range keys {
		minTS := engine.tso.Next()
		if minTS <= t.startTS {
			minTS = t.startTS + 1
		}
		t.minCommit[key] = minTS
	}
	if t.async {
		// All async locks advertise the same transaction-wide lower bound.
		// This is the maximum of the independently reserved per-key bounds and
		// makes recovery from any surviving secondary authoritative even if the
		// primary record is lost.
		var maxMin uint64
		for _, key := range keys {
			if t.minCommit[key] > maxMin {
				maxMin = t.minCommit[key]
			}
		}
		for _, key := range keys {
			t.minCommit[key] = maxMin
		}
	}

	deadline := time.Now().Add(engine.lockWait)
	for {
		engine.mu.Lock()
		err := engine.preflightLocked(keys, t.startTS)
		if err == nil {
			break
		}
		engine.mu.Unlock()
		if !errors.Is(err, ErrLocked) || engine.lockWait <= 0 || !time.Now().Before(deadline) {
			return err
		}
		time.Sleep(2 * time.Millisecond)
	}

	expireAt := engine.expiryDeadline()
	written := make([]string, 0, len(keys))
	// Write the primary first.  This ordering makes the all-secondary recovery
	// proof sound: if every secondary lock exists, the primary prewrite must
	// already have happened even if its lock record is later lost.
	writeOrder := make([]string, 0, len(keys))
	writeOrder = append(writeOrder, primary)
	for _, key := range keys {
		if key != primary {
			writeOrder = append(writeOrder, key)
		}
	}
	for _, key := range writeOrder {
		write := t.writes[key]

		if err := engine.fault(FaultBeforeDataWrite, key); err != nil {
			engine.mu.Unlock()
			return err
		}
		var err error
		if write.kind == OpPut {
			err = engine.store.Put(CFData, DataKey(key, t.startTS), write.value)
		} else {
			err = engine.store.Delete(CFData, DataKey(key, t.startTS))
		}
		if err != nil {
			return t.failPrewriteLocked(engine, append(written, key), err)
		}
		if err := engine.fault(FaultAfterDataWrite, key); err != nil {
			engine.mu.Unlock()
			return err
		}

		lock := Lock{
			Primary:     primary,
			StartTS:     t.startTS,
			MinCommitTS: t.minCommit[key],
			TTL:         engine.ttlMillis(),
			ExpireAt:    expireAt,
			AsyncCommit: t.async,
			Secondaries: cloneStrings(secondaries),
			Keys:        cloneStrings(keys),
			Kind:        write.kind,
		}
		if err := engine.fault(FaultBeforeLockWrite, key); err != nil {
			engine.mu.Unlock()
			return err
		}
		if err := engine.store.Put(CFLock, []byte(key), EncodeLock(lock)); err != nil {
			return t.failPrewriteLocked(engine, append(written, key), err)
		}
		written = append(written, key)
		if err := engine.fault(FaultAfterLockWrite, key); err != nil {
			engine.mu.Unlock()
			return err
		}
	}

	t.primary = primary
	t.keys = keys
	t.state = txnPrewritten
	engine.mu.Unlock()
	return nil
}

func (t *Txn) failPrewriteLocked(engine *Engine, written []string, cause error) error {
	_ = engine.rollbackKeysAtLocked(written, t.startTS)
	engine.mu.Unlock()
	return cause
}

// Commit makes the transaction durable.  A sync-commit transaction commits the
// primary and then every secondary before returning.  An async-commit
// transaction commits the primary and returns; readers resolve the remaining
// locks with the commit record or with max(min_commit_ts).
//
// If Commit is called before Prewrite, prewrite is performed implicitly.
func (t *Txn) Commit() error {
	t.mu.Lock()
	defer t.mu.Unlock()

	switch t.state {
	case txnCommitted:
		return nil
	case txnRolledBack:
		return ErrTxnRolledBack
	case txnOpen:
		if err := t.prewriteLocked(nil); err != nil {
			return err
		}
	}

	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.commitLocked()
}

// CommitAsync is an alias for Commit after enabling async commit.
func (t *Txn) CommitAsync() error {
	t.SetAsyncCommit(true)
	return t.Commit()
}

func (t *Txn) commitLocked() error {
	engine := t.engine
	if len(t.writes) == 0 {
		t.state = txnCommitted
		return nil
	}
	if t.primary == "" {
		return ErrNoPrimary
	}

	// A resolver may have won the race while this client was paused.  A commit
	// record means the transaction committed and the client may safely finish;
	// a rollback marker means the client lost and must not resurrect the data.
	if record, ok, err := engine.findTxnCommitLocked(t.primary, t.startTS); err != nil {
		return err
	} else if ok {
		t.commitTS = record.CommitTS
		t.state = txnCommitted
		if !t.async {
			return engine.commitKeysLocked(t.primary, t.keys, t.startTS, record.CommitTS)
		}
		return nil
	}
	if ok, err := engine.hasRollbackLocked(t.primary, t.startTS); err != nil {
		return err
	} else if ok {
		t.state = txnRolledBack
		return ErrTxnRolledBack
	}

	lock, ok, err := engine.readLockLocked(t.primary)
	if err != nil {
		return err
	}
	if !ok || lock.StartTS != t.startTS {
		return ErrLockMissing
	}

	// Validate the rest of the write set before making the irreversible primary
	// decision.  In particular, a stale secondary that was already rolled back
	// makes a delayed commit illegal.
	for _, key := range t.keys {
		ok, err := engine.hasRollbackLocked(key, t.startTS)
		if err != nil {
			return err
		}
		if ok {
			t.state = txnRolledBack
			return ErrTxnRolledBack
		}
	}

	var commitTS uint64
	if t.async {
		for _, key := range t.keys {
			if minTS := t.minCommit[key]; minTS > commitTS {
				commitTS = minTS
			}
		}
		// Prefer the durable per-lock values.  They are authoritative if a
		// secondary constraint advanced after prewrite or the local transaction
		// object was constructed by a recovering client.
		for _, key := range t.keys {
			lock, ok, err := engine.readLockLocked(key)
			if err != nil {
				return err
			}
			if ok && lock.StartTS == t.startTS && lock.MinCommitTS > commitTS {
				commitTS = lock.MinCommitTS
			}
		}
		if commitTS <= t.startTS {
			commitTS = t.startTS + 1
		}
		engine.tso.Observe(commitTS)
	} else {
		commitTS = engine.tso.Next()
		if commitTS <= t.startTS {
			commitTS = t.startTS + 1
			engine.tso.Observe(commitTS)
		}
		for _, key := range t.keys {
			if t.minCommit[key] >= commitTS {
				commitTS = t.minCommit[key] + 1
				engine.tso.Observe(commitTS)
			}
		}
	}
	t.commitTS = commitTS

	if err := engine.fault(FaultBeforePrimaryCommit, t.primary); err != nil {
		return err
	}
	if err := engine.putCommitRecordLocked(t.primary, t.startTS, commitTS, lock.Kind); err != nil {
		return err
	}
	// Beyond this point the transaction is committed even if the coordinator
	// dies: resolution can reconstruct the decision from the primary record.
	t.state = txnCommitted

	if err := engine.fault(FaultAfterPrimaryCommit, t.primary); err != nil {
		return err
	}
	if err := engine.deleteOwnLockLocked(t.primary, t.startTS); err != nil {
		return err
	}

	if t.async {
		// Leaving secondary locks is intentional.  They are resolved lazily by
		// readers using the primary record (or max min_commit_ts if the primary
		// record is lost).
		return nil
	}

	for _, key := range t.keys {
		if key == t.primary {
			continue
		}
		if err := engine.fault(FaultBeforeSecondaryCommit, key); err != nil {
			return err
		}
		if err := engine.commitOneKeyLocked(key, t.startTS, commitTS); err != nil {
			return err
		}
		if err := engine.fault(FaultAfterSecondaryCommit, key); err != nil {
			return err
		}
	}
	return nil
}

// Rollback removes this transaction's locks and writes rollback records.
func (t *Txn) Rollback() error {
	t.mu.Lock()
	defer t.mu.Unlock()

	switch t.state {
	case txnRolledBack:
		return nil
	case txnCommitted:
		return ErrAlreadyCommitted
	}

	engine := t.engine
	engine.mu.Lock()
	defer engine.mu.Unlock()

	keys := t.keys
	if len(keys) == 0 {
		keys = sortedKeys(t.writes)
	}
	if len(keys) == 0 {
		t.state = txnRolledBack
		return nil
	}

	for _, key := range keys {
		if _, ok, err := engine.findTxnCommitLocked(key, t.startTS); err != nil {
			return err
		} else if ok {
			t.state = txnCommitted
			return ErrAlreadyCommitted
		}
	}

	if err := engine.fault(FaultBeforeRollback, t.primary); err != nil {
		return err
	}
	if err := engine.rollbackKeysAtLocked(keys, t.startTS); err != nil {
		return err
	}
	t.state = txnRolledBack
	return nil
}

// Abort is an alias for Rollback.
func (t *Txn) Abort() error { return t.Rollback() }

// Closed reports whether the transaction can no longer buffer writes.
func (t *Txn) Closed() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.state == txnCommitted || t.state == txnRolledBack
}
