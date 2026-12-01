// Package ssi implements an in-memory ordered key-value storage engine with
// multiversion concurrency control and Serializable Snapshot Isolation.
//
// Keys are arbitrary byte strings and ranges use the half-open interval
// [low, high). The package has no third-party dependencies.
package ssi

import (
	"bytes"
	"fmt"
	"sort"
	"sync"
)

// Status is the lifecycle state of a transaction.
type Status int

const (
	// StatusActive means the transaction can still execute operations.
	StatusActive Status = iota
	// StatusCommitted means all its writes are visible to later snapshots.
	StatusCommitted
	// StatusRolledBack means its private writes and locks were discarded.
	StatusRolledBack
	// StatusAborted means SSI or MVCC validation rejected the transaction.
	StatusAborted
)

// String returns a stable textual status.
func (s Status) String() string {
	switch s {
	case StatusActive:
		return "active"
	case StatusCommitted:
		return "committed"
	case StatusRolledBack:
		return "rolled_back"
	case StatusAborted:
		return "aborted"
	default:
		return "unknown"
	}
}

// KeyValue is one returned range record.
type KeyValue struct {
	Key   []byte
	Value []byte
}

type version struct {
	txID      uint64
	commitSeq uint64
	value     []byte
	deleted   bool
}

type change struct {
	key     []byte
	value   []byte
	deleted bool
}

// predicate is a SIREAD lock. A point predicate matches one key; a range
// predicate matches the half-open interval [low, high). A nil bound means
// that side is unbounded.
type predicate struct {
	id    uint64
	owner uint64
	point bool
	key   []byte
	low   []byte
	high  []byte
}

func (p *predicate) matches(key []byte) bool {
	if p.point {
		return bytes.Equal(p.key, key)
	}
	if p.low != nil && bytes.Compare(key, p.low) < 0 {
		return false
	}
	if p.high != nil && bytes.Compare(key, p.high) >= 0 {
		return false
	}
	return true
}

type rwEdge struct {
	reader uint64
	writer uint64
}

// Engine is a goroutine-safe in-memory MVCC/SSI database.
type Engine struct {
	mu sync.Mutex

	closed          bool
	nextTxID        uint64
	nextPredicateID uint64
	commitSeq       uint64

	active        map[uint64]*Tx
	transactions  map[uint64]*Tx
	predicates    map[uint64][]*predicate
	pendingWrites map[string]map[uint64]*change
	versions      map[string][]*version
	keyOrder      []string
	edges         map[uint64]map[uint64]*rwEdge
}

// Tx is one SSI transaction. Each Tx must be used by at most one goroutine at
// a time; the engine itself is safe for many concurrent transactions.
type Tx struct {
	engine *Engine

	id       uint64
	snapshot uint64
	state    Status

	commitSeq   uint64
	changes     map[string]*change
	inConflict  bool
	outConflict bool
	abortReason string
}

// New creates an empty engine.
func New() *Engine {
	return &Engine{
		active:        make(map[uint64]*Tx),
		transactions:  make(map[uint64]*Tx),
		predicates:    make(map[uint64][]*predicate),
		pendingWrites: make(map[string]map[uint64]*change),
		versions:      make(map[string][]*version),
		edges:         make(map[uint64]map[uint64]*rwEdge),
	}
}

// Begin starts a transaction at the current committed snapshot.
func (e *Engine) Begin() (*Tx, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if e.closed {
		return nil, ErrClosed
	}

	e.nextTxID++
	tx := &Tx{
		engine:   e,
		id:       e.nextTxID,
		snapshot: e.commitSeq,
		state:    StatusActive,
		changes:  make(map[string]*change),
	}
	e.active[tx.id] = tx
	e.transactions[tx.id] = tx
	e.predicates[tx.id] = nil
	e.gcLocked()
	return tx, nil
}

// Close marks the engine closed and terminates active transactions.
func (e *Engine) Close() error {
	e.mu.Lock()
	defer e.mu.Unlock()

	if e.closed {
		return nil
	}
	e.closed = true

	for id, tx := range e.active {
		tx.state = StatusRolledBack
		tx.abortReason = "engine closed"
		e.cleanupTransactionGraphLocked(id)
	}
	e.active = make(map[uint64]*Tx)
	return nil
}

// ID returns the engine-local transaction identifier.
func (t *Tx) ID() uint64 {
	return t.id
}

// Snapshot returns the MVCC commit sequence used by this transaction.
func (t *Tx) Snapshot() uint64 {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.snapshot
}

// Status returns the current transaction status.
func (t *Tx) Status() Status {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.state
}

// Committed reports whether Commit succeeded.
func (t *Tx) Committed() bool {
	return t.Status() == StatusCommitted
}

// Aborted reports whether SSI or MVCC aborted the transaction.
func (t *Tx) Aborted() bool {
	return t.Status() == StatusAborted
}

// InConflict reports the SSI in-conflict flag: an rw edge points into this
// transaction because its write conflicts with another transaction's SIREAD
// predicate.
func (t *Tx) InConflict() bool {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.inConflict
}

// OutConflict reports the SSI out-conflict flag: this transaction's SIREAD
// predicate is the source of an rw antidependency to a later writer.
func (t *Tx) OutConflict() bool {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.outConflict
}

// ActiveTransactions returns the number of transactions not yet finished.
func (e *Engine) ActiveTransactions() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return len(e.active)
}

// OldestActiveSnapshot returns the smallest snapshot sequence among active
// transactions, or zero when no transaction is active.
func (e *Engine) OldestActiveSnapshot() uint64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.watermarkLocked()
}

// SIREADLockCount returns the number of point/range SIREAD predicate locks
// currently retained, including locks kept after commit for an older active
// watermark.
func (e *Engine) SIREADLockCount() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	count := 0
	for _, locks := range e.predicates {
		count += len(locks)
	}
	return count
}

func (e *Engine) watermarkLocked() uint64 {
	watermark := e.commitSeq
	for _, tx := range e.active {
		if tx.snapshot < watermark {
			watermark = tx.snapshot
		}
	}
	return watermark
}

func (t *Tx) checkActiveLocked() error {
	if t.engine.closed {
		return ErrClosed
	}
	switch t.state {
	case StatusActive:
		return nil
	case StatusAborted:
		return &ConflictError{
			TxID:   t.id,
			Reason: t.abortReason,
			cause:  ErrTxAborted,
		}
	case StatusCommitted:
		return fmt.Errorf("%w: transaction %d", ErrTxDone, t.id)
	case StatusRolledBack:
		return fmt.Errorf("%w: transaction %d", ErrTxDone, t.id)
	default:
		return fmt.Errorf("%w: transaction %d", ErrTxDone, t.id)
	}
}

func cloneBytes(in []byte) []byte {
	if in == nil {
		return nil
	}
	out := make([]byte, len(in))
	copy(out, in)
	return out
}

func (e *Engine) insertKeyOrderLocked(key string) {
	index := sort.SearchStrings(e.keyOrder, key)
	if index < len(e.keyOrder) && e.keyOrder[index] == key {
		return
	}
	e.keyOrder = append(e.keyOrder, "")
	copy(e.keyOrder[index+1:], e.keyOrder[index:])
	e.keyOrder[index] = key
}

func (e *Engine) addPointPredicateLocked(tx *Tx, key []byte) *predicate {
	e.nextPredicateID++
	lock := &predicate{
		id:    e.nextPredicateID,
		owner: tx.id,
		point: true,
		key:   cloneBytes(key),
	}
	e.predicates[tx.id] = append(e.predicates[tx.id], lock)
	return lock
}

func (e *Engine) addRangePredicateLocked(tx *Tx, low, high []byte) *predicate {
	e.nextPredicateID++
	lock := &predicate{
		id:    e.nextPredicateID,
		owner: tx.id,
		point: false,
		low:   cloneBytes(low),
		high:  cloneBytes(high),
	}
	e.predicates[tx.id] = append(e.predicates[tx.id], lock)
	return lock
}

func (e *Engine) readVersionLocked(tx *Tx, key string) (value []byte, deleted bool, found bool) {
	if change, ok := tx.changes[key]; ok {
		if change.deleted {
			return nil, true, true
		}
		return cloneBytes(change.value), false, true
	}

	for _, version := range e.versions[key] {
		if version.commitSeq <= tx.snapshot {
			if version.deleted {
				return nil, true, true
			}
			return cloneBytes(version.value), false, true
		}
	}
	return nil, false, false
}
