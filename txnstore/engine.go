// Package txnstore implements a single-process, zero-dependency model of the
// transaction layer of a multi-replica distributed SQL database.
//
// It bundles the four mechanisms that together provide serializable
// snapshot isolation without atomic clocks:
//
//   - multi-version key storage (MVCC) with per-version origin metadata;
//   - write intents backed by TxnRecord state machines
//     (PENDING/STAGING/COMMITTED/ABORTED);
//   - uncertainty intervals with read refresh instead of full retries;
//   - priority-based Push arbitration with a wait-for graph whose cycles
//     deterministically abort the lowest-priority (smallest TxnID on ties)
//     transaction.
//
// The engine models every replica coordinator inside one process: each
// transaction carries its coordinator's NodeID, and versions remember the
// node that created them, so cross-node uncertainty semantics can be
// exercised deterministically in tests.
package txnstore

import (
	"context"
	"errors"
	"sync"
	"time"

	"prescreen.local/ps-3799ff84aa/hlc"
)

// TxnStatus is the state of a TxnRecord.
type TxnStatus int

const (
	// PENDING is the initial state of an active transaction.
	PENDING TxnStatus = iota
	// STAGING marks a transaction whose writes are durably replicated at
	// the provisional commit timestamp but whose record is not yet
	// explicitly committed. It can no longer have its timestamp pushed.
	STAGING
	// COMMITTED is the final, successful state.
	COMMITTED
	// ABORTED is the final, failed state.
	ABORTED
)

// String renders the status name.
func (s TxnStatus) String() string {
	switch s {
	case PENDING:
		return "PENDING"
	case STAGING:
		return "STAGING"
	case COMMITTED:
		return "COMMITTED"
	case ABORTED:
		return "ABORTED"
	default:
		return "UNKNOWN"
	}
}

// TxnID identifies a transaction and also serves as the deterministic
// deadlock tie-breaker.
type TxnID string

// NodeID identifies a replica coordinator.
type NodeID string

// TxnRecord is the authoritative per-transaction record.
type TxnRecord struct {
	ID       TxnID
	Node     NodeID
	Status   TxnStatus
	ReadTS   hlc.Timestamp
	WriteTS  hlc.Timestamp
	OrigTS   hlc.Timestamp
	Priority int32
}

// Intent is an uncommitted write pointer attached to a key.
type Intent struct {
	Key   string
	TxnID TxnID
	Value []byte
	TS    hlc.Timestamp
}

// Version is one committed MVCC value for a key.
type Version struct {
	TS     hlc.Timestamp
	Value  []byte
	Origin NodeID
}

// Config configures an Engine.
type Config struct {
	// MaxOffset is the maximum tolerated clock skew between nodes. It
	// defines the uncertainty interval (readTS, origTS+MaxOffset].
	MaxOffset time.Duration
	// HLC is the shared local HLC clock. A fresh clock is created when nil.
	HLC *hlc.Clock
	// AsyncCleanup, when true, leaves committed intents in place and
	// resolves them on a background goroutine or on demand, mirroring
	// CockroachDB's asynchronous intent cleanup.
	AsyncCleanup bool
}

// Engine is the MVCC store plus transaction coordinator. All methods are
// safe for concurrent use.
type Engine struct {
	mu        sync.Mutex
	cond      *sync.Cond
	clock     *hlc.Clock
	maxOffset int64
	async     bool

	txns     map[TxnID]*Transaction
	versions map[string][]mvccVersion
	intents  map[string]*Intent
	waitFor  map[TxnID]map[TxnID]struct{}
}

type mvccVersion struct {
	ts     hlc.Timestamp
	value  []byte
	origin NodeID
}

// NewEngine constructs an Engine.
func NewEngine(cfg Config) *Engine {
	if cfg.MaxOffset <= 0 {
		panic("txnstore: MaxOffset must be positive")
	}
	clock := cfg.HLC
	if clock == nil {
		clock = hlc.NewClock(cfg.MaxOffset)
	}
	e := &Engine{
		clock:     clock,
		maxOffset: int64(cfg.MaxOffset),
		async:     cfg.AsyncCleanup,
		txns:      make(map[TxnID]*Transaction),
		versions:  make(map[string][]mvccVersion),
		intents:   make(map[string]*Intent),
		waitFor:   make(map[TxnID]map[TxnID]struct{}),
	}
	e.cond = sync.NewCond(&e.mu)
	return e
}

// HLC exposes the engine's hybrid logical clock.
func (e *Engine) HLC() *hlc.Clock { return e.clock }

// MaxOffset returns the configured uncertainty bound.
func (e *Engine) MaxOffset() time.Duration { return time.Duration(e.maxOffset) }

// BeginTxn starts a transaction coordinated by node with the given priority.
// It fails with ErrTxnAlreadyExists when the ID is in use.
func (e *Engine) BeginTxn(id TxnID, node NodeID, priority int32) (*Transaction, error) {
	ts := e.clock.Now()

	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.txns[id]; ok {
		return nil, ErrTxnAlreadyExists
	}
	txn := &Transaction{
		engine:   e,
		id:       id,
		node:     node,
		status:   PENDING,
		readTS:   ts,
		writeTS:  ts,
		origTS:   ts,
		priority: priority,
		readSet:  make(map[string]struct{}),
	}
	txn.cond = sync.NewCond(&e.mu)
	e.txns[id] = txn
	return txn, nil
}

// Record returns a snapshot copy of a transaction record. The boolean is
// false when the transaction is unknown.
func (e *Engine) Record(id TxnID) (TxnRecord, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	txn, ok := e.txns[id]
	if !ok {
		return TxnRecord{}, false
	}
	return e.recordLocked(txn), true
}

// IntentCount returns the number of unresolved intents currently stored.
func (e *Engine) IntentCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.intents)
}

// Versions returns the committed versions of key in ascending timestamp
// order. It is intended for diagnostics and tests.
func (e *Engine) Versions(key string) []Version {
	e.mu.Lock()
	defer e.mu.Unlock()
	raw := e.versions[key]
	out := make([]Version, 0, len(raw))
	for _, v := range raw {
		out = append(out, Version{TS: v.ts, Value: append([]byte(nil), v.value...), Origin: v.origin})
	}
	return out
}

// ResolveIntents deterministically resolves all intents whose owning
// transaction has reached a final state and returns the number cleaned up.
func (e *Engine) ResolveIntents() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.resolveIntentsLocked()
}

func (e *Engine) resolveIntentsLocked() int {
	resolved := 0
	for key, intent := range e.intents {
		txn, ok := e.txns[intent.TxnID]
		if !ok {
			delete(e.intents, key)
			resolved++
			continue
		}
		switch txn.status {
		case COMMITTED:
			e.materializeLocked(txn, key, intent.Value)
			delete(e.intents, key)
			resolved++
		case ABORTED:
			delete(e.intents, key)
			resolved++
		}
	}
	return resolved
}

// materializeLocked turns an intent value into a committed version at the
// owner's final write timestamp.
func (e *Engine) materializeLocked(txn *Transaction, key string, value []byte) {
	ts := txn.writeTS
	versions := e.versions[key]
	for i := len(versions) - 1; i >= 0; i-- {
		if versions[i].ts == ts {
			versions[i].value = append([]byte(nil), value...)
			versions[i].origin = txn.node
			e.versions[key] = versions
			return
		}
	}
	e.versions[key] = append(versions, mvccVersion{
		ts:     ts,
		value:  append([]byte(nil), value...),
		origin: txn.node,
	})
}

func (e *Engine) recordLocked(txn *Transaction) TxnRecord {
	return TxnRecord{
		ID:       txn.id,
		Node:     txn.node,
		Status:   txn.status,
		ReadTS:   txn.readTS,
		WriteTS:  txn.writeTS,
		OrigTS:   txn.origTS,
		Priority: txn.priority,
	}
}

// waitOnLocked blocks the calling transaction on its own condition
// variable until it is woken (by an abort, commit or intent cleanup) or
// ctx is cancelled. Per-transaction conditions make wake-ups targeted and
// immune to lost broadcasts. The caller must hold e.mu.
func (e *Engine) waitOnLocked(ctx context.Context, waiter *Transaction) error {
	done := ctx.Done()
	if done == nil {
		waiter.cond.Wait()
		return nil
	}

	stop := make(chan struct{})
	defer close(stop)
	go func() {
		select {
		case <-done:
			e.mu.Lock()
			waiter.cond.Broadcast()
			e.mu.Unlock()
		case <-stop:
		}
	}()

	waiter.cond.Wait()
	return ctx.Err()
}

// wakeAllLocked broadcasts to every transaction condition so blocked
// arbitrations re-evaluate after any state change.
func (e *Engine) wakeAllLocked() {
	for _, txn := range e.txns {
		txn.cond.Broadcast()
	}
}

// Common transaction-layer errors.
var (
	// ErrReadWithinUncertaintyRetry is returned when a read refresh fails:
	// the caller must restart the whole transaction at the new timestamp.
	ErrReadWithinUncertaintyRetry = errors.New("txnstore: read within uncertainty interval, retry required")
	// ErrTxnAborted is returned when the transaction record is ABORTED.
	ErrTxnAborted = errors.New("txnstore: transaction aborted")
	// ErrTxnCommitted is returned when a mutating call hits a COMMITTED txn.
	ErrTxnCommitted = errors.New("txnstore: transaction already committed")
	// ErrWriteTooOld is returned when a write timestamp lost the race.
	ErrWriteTooOld = errors.New("txnstore: write timestamp too old")
	// ErrTxnAlreadyExists is returned by BeginTxn on ID collisions.
	ErrTxnAlreadyExists = errors.New("txnstore: transaction id already exists")
)
