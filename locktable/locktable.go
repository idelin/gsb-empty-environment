// Package locktable implements a zero-dependency, in-memory distributed
// lock table with intent conflict arbitration (PushTxn) and a
// wait-for-graph deadlock detector for a single CockroachDB-style range.
//
// The package models:
//
//   - Multi-key write intents owned by at most one active transaction.
//   - Read/write versus write/write conflict classification and priority
//     based pushing: high-priority readers push the holder's timestamp,
//     high-priority writers abort the holder.
//   - Per-key FIFO wait queues with asynchronous deadlock probes.
//   - A deterministic wait-for-graph cycle breaker that aborts the
//     lowest-priority transaction on a cycle (largest txn ID on ties) and
//     propagates wake-ups along the blocked chain.
package locktable

import (
	"bytes"
	"errors"
	"sync"
	"time"

	"prescreen.local/ps-aa6816a96b/tscache"
)

// ErrAborted is returned by blocked lock attempts when the waiting
// transaction is chosen as a deadlock victim or aborted externally.
var ErrAborted = errors.New("locktable: transaction aborted")

// ErrTimeout is returned when a blocked lock attempt exhausts its wait
// budget without acquiring the lock.
var ErrTimeout = errors.New("locktable: lock acquisition timed out")

// ConflictKind distinguishes the two intent conflict classes.
type ConflictKind int

const (
	// ConflictReadWrite is a reader blocked on another transaction's intent.
	ConflictReadWrite ConflictKind = iota
	// ConflictWriteWrite is a writer blocked on another transaction's intent.
	ConflictWriteWrite
)

// TxnStatus is the lifecycle state of a tracked transaction.
type TxnStatus int

const (
	TxnActive TxnStatus = iota
	TxnCommitted
	TxnAborted
)

// Txn is a handle for one distributed transaction.
type Txn struct {
	id       []byte
	priority int32
	ts       tscache.Timestamp
	status   TxnStatus

	mu      sync.Mutex
	waiters []chan struct{}
}

// ID returns the immutable transaction identifier.
func (t *Txn) ID() []byte { return t.id }

// Priority returns the transaction's priority.
func (t *Txn) Priority() int32 { return t.priority }

// Timestamp returns the transaction's current (possibly pushed) timestamp.
func (t *Txn) Timestamp() tscache.Timestamp {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.ts
}

// Status returns the current lifecycle status.
func (t *Txn) Status() TxnStatus {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.status
}

// Done returns a channel closed when the transaction commits or aborts.
func (t *Txn) Done() <-chan struct{} {
	t.mu.Lock()
	defer t.mu.Unlock()
	if len(t.waiters) == 0 {
		t.waiters = []chan struct{}{make(chan struct{})}
	}
	return t.waiters[0]
}

func (t *Txn) signalDone() {
	for _, ch := range t.waiters {
		close(ch)
	}
	t.waiters = nil
}

// waiter represents one queued lock request on a key.
type waiter struct {
	txn    *Txn
	kind   ConflictKind
	notify chan struct{}
}

// lockState holds the single intent and the FIFO wait queue for one key.
type lockState struct {
	holder *Txn
	queue  []*waiter
}

// LockTable coordinates intents, wait queues and deadlock detection.
type LockTable struct {
	mu     sync.Mutex
	txns   map[string]*Txn
	locks  map[string]*lockState
	intent map[string]map[string]struct{} // txnID -> key set

	detector *detector
}

// New creates an empty lock table and starts its deadlock detector.
func New() *LockTable {
	lt := &LockTable{
		txns:   make(map[string]*Txn),
		locks:  make(map[string]*lockState),
		intent: make(map[string]map[string]struct{}),
	}
	lt.detector = newDetector(lt)
	return lt
}

// Close stops the background deadlock detector.
func (lt *LockTable) Close() {
	lt.detector.close()
}

// NewTxn registers a transaction with the given priority and initial
// timestamp. Re-registering the same ID returns the existing handle.
func (lt *LockTable) NewTxn(id []byte, priority int32, startTs tscache.Timestamp) *Txn {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	if existing, ok := lt.txns[string(id)]; ok {
		return existing
	}
	txn := &Txn{
		id:       append([]byte(nil), id...),
		priority: priority,
		ts:       startTs,
		status:   TxnActive,
	}
	lt.txns[string(id)] = txn
	lt.intent[string(id)] = map[string]struct{}{}
	return txn
}

// AcquireRead performs a snapshot read of key k. If another transaction
// holds the intent, the reader either pushes the holder's timestamp past
// its own read timestamp (higher priority) or blocks in the wait queue
// (equal/lower priority), registering an asynchronous deadlock probe.
//
// A zero timeout blocks until the lock is released, the transaction is
// aborted, or a deadlock cycle is broken.
func (lt *LockTable) AcquireRead(txn *Txn, key []byte, timeout time.Duration) error {
	return lt.acquire(txn, key, ConflictReadWrite, timeout)
}

// AcquireWrite places a write intent on key k. On a write/write conflict
// the higher-priority writer aborts the holder; otherwise it blocks in the
// wait queue and registers an asynchronous deadlock probe.
func (lt *LockTable) AcquireWrite(txn *Txn, key []byte, timeout time.Duration) error {
	return lt.acquire(txn, key, ConflictWriteWrite, timeout)
}

func (lt *LockTable) acquire(txn *Txn, key []byte, kind ConflictKind, timeout time.Duration) error {
	if txn.Status() != TxnActive {
		return ErrAborted
	}

	var waitCh chan struct{}
	for {
		lt.mu.Lock()
		if txn.status != TxnActive {
			lt.mu.Unlock()
			return ErrAborted
		}
		state := lt.locks[string(key)]
		if state == nil || state.holder == nil || state.holder == txn {
			lt.grantLocked(txn, key, kind)
			lt.mu.Unlock()
			return nil
		}

		holder := state.holder
		if txn.priority > holder.priority {
			switch kind {
			case ConflictReadWrite:
				// Push the holder's write timestamp to just after the
				// reader's timestamp, then let the read proceed without
				// taking a durable lock.
				lt.pushTimestampLocked(holder, txn.ts.Next())
				lt.mu.Unlock()
				return nil
			case ConflictWriteWrite:
				lt.abortLocked(holder)
				lt.wakeKeyLocked(key)
				lt.mu.Unlock()
				continue
			}
		}

		if waitCh == nil {
			waitCh = make(chan struct{}, 1)
			w := &waiter{txn: txn, kind: kind, notify: waitCh}
			state.queue = append(state.queue, w)
			// Asynchronous wait-for edge: txn waits on holder.
			lt.detector.addEdge(string(txn.id), string(holder.id))
		}
		lt.mu.Unlock()

		var timeoutCh <-chan time.Time
		var timer *time.Timer
		if timeout > 0 {
			timer = time.NewTimer(timeout)
			timeoutCh = timer.C
		}
		select {
		case <-waitCh:
			if timer != nil {
				timer.Stop()
			}
			// Re-check ownership and transaction state on the next loop.
			// Reset the channel so a still-blocked request re-enqueues and
			// receives future wake-ups instead of silently dropping them.
			waitCh = nil
		case <-txn.Done():
			if timer != nil {
				timer.Stop()
			}
			lt.removeWaiter(txn, key)
			return ErrAborted
		case <-timeoutCh:
			lt.removeWaiter(txn, key)
			return ErrTimeout
		}
	}
}

// grantLocked installs the intent for a writer and records the ownership.
// Readers do not take durable locks.
func (lt *LockTable) grantLocked(txn *Txn, key []byte, kind ConflictKind) {
	if kind == ConflictReadWrite {
		return
	}
	state := lt.locks[string(key)]
	if state == nil {
		state = &lockState{}
		lt.locks[string(key)] = state
	}
	state.holder = txn
	lt.intent[string(txn.id)][string(key)] = struct{}{}
}

// removeWaiter detaches a timed-out waiter and drops its graph edge.
func (lt *LockTable) removeWaiter(txn *Txn, key []byte) {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	state := lt.locks[string(key)]
	if state == nil {
		return
	}
	for i, w := range state.queue {
		if w.txn == txn {
			state.queue = append(state.queue[:i], state.queue[i+1:]...)
			lt.detector.removeWaiter(string(txn.id))
			return
		}
	}
}

// Commit releases every intent held by the transaction and wakes all
// queued waiters.
func (lt *LockTable) Commit(txn *Txn) {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	if txn.status != TxnActive {
		return
	}
	txn.mu.Lock()
	txn.status = TxnCommitted
	txn.signalDone()
	txn.mu.Unlock()
	lt.releaseAllLocked(txn)
	lt.detector.removeNode(string(txn.id))
}

// Abort cancels the transaction, releases its intents and wakes every
// blocked waiter. It is safe to call on an already finished transaction.
func (lt *LockTable) Abort(txn *Txn) {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	if txn.status != TxnActive {
		return
	}
	lt.abortLocked(txn)
}

func (lt *LockTable) abortLocked(txn *Txn) {
	txn.mu.Lock()
	txn.status = TxnAborted
	txn.signalDone()
	txn.mu.Unlock()

	// Detach the aborted transaction from every queue it is waiting on and
	// wake its blocked goroutine directly; otherwise it would only be
	// resumed when an unrelated holder happens to release the key.
	lt.detachWaiterLocked(txn)

	for key := range lt.intent[string(txn.id)] {
		lt.wakeKeyLocked([]byte(key))
	}
	lt.releaseAllLocked(txn)
	lt.detector.removeNode(string(txn.id))
}

// detachWaiterLocked removes txn from every lock wait queue and signals
// its per-request channel so a blocked acquire returns via the Done path.
func (lt *LockTable) detachWaiterLocked(txn *Txn) {
	removed := false
	for _, state := range lt.locks {
		kept := state.queue[:0]
		for _, w := range state.queue {
			if w.txn == txn {
				removed = true
				select {
				case w.notify <- struct{}{}:
				default:
				}
				continue
			}
			kept = append(kept, w)
		}
		state.queue = kept
	}
	if removed {
		lt.detector.removeWaiter(string(txn.id))
	}
}

// releaseAllLocked drops every intent owned by txn and wakes the queues.
func (lt *LockTable) releaseAllLocked(txn *Txn) {
	for key := range lt.intent[string(txn.id)] {
		state := lt.locks[key]
		if state != nil && state.holder == txn {
			state.holder = nil
			lt.wakeKeyLocked([]byte(key))
		}
	}
	delete(lt.intent, string(txn.id))
}

// wakeKeyLocked signals queued waiters in FIFO order. All current waiters
// are woken; each re-enters acquire and either wins the now-free intent or
// re-enqueues, which keeps the chain moving without livelock.
func (lt *LockTable) wakeKeyLocked(key []byte) {
	state := lt.locks[string(key)]
	if state == nil {
		return
	}
	var live, dead []*waiter
	for _, w := range state.queue {
		if w.txn.status != TxnActive {
			dead = append(dead, w)
			continue
		}
		live = append(live, w)
	}
	state.queue = nil
	for _, w := range dead {
		// Detach stale graph edges belonging to finished transactions.
		lt.detector.removeWaiter(string(w.txn.id))
	}
	for _, w := range live {
		select {
		case w.notify <- struct{}{}:
		default:
		}
	}
}

// pushTimestampLocked raises txn's timestamp to at least minTs, matching
// the PushTxn timestamp push used for read/write conflicts.
func (lt *LockTable) pushTimestampLocked(txn *Txn, minTs tscache.Timestamp) {
	txn.mu.Lock()
	defer txn.mu.Unlock()
	if txn.ts.Less(minTs) {
		txn.ts = minTs
	}
}

// Holder returns the transaction currently holding the intent on key, or
// nil when the key is free. Intended for tests and diagnostics.
func (lt *LockTable) Holder(key []byte) *Txn {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	state := lt.locks[string(key)]
	if state == nil {
		return nil
	}
	return state.holder
}

// QueueLen returns the number of waiters queued on key.
func (lt *LockTable) QueueLen(key []byte) int {
	lt.mu.Lock()
	defer lt.mu.Unlock()
	state := lt.locks[string(key)]
	if state == nil {
		return 0
	}
	return len(state.queue)
}

// victimLess implements deterministic victim ordering: the lower-priority
// transaction loses; on equal priorities the lexicographically larger
// transaction ID loses.
func victimLess(txns map[string]*Txn, a, b string) bool {
	ta, tb := txns[a], txns[b]
	if ta.priority != tb.priority {
		return ta.priority < tb.priority
	}
	return bytes.Compare(ta.id, tb.id) > 0
}
