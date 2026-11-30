package ssilock

import (
	"errors"
	"sync"
)

// ErrSerializationFailure is returned by operations (or at Commit) of a
// transaction chosen as the SSI abort victim.
var ErrSerializationFailure = errors.New("ssilock: serialization failure (SQLSTATE 40001)")

// ErrReadOnly is returned when a READ ONLY (including safe-snapshot)
// transaction attempts a write operation.
var ErrReadOnly = errors.New("ssilock: transaction is read only")

// RelationID, PageID and TupleID identify the three physical granularities.
type (
	RelationID uint64
	PageID     uint64
	TupleID    uint64
)

// PageKey identifies a page within a relation; TupleKey identifies a tuple.
type (
	PageKey struct {
		Rel  RelationID
		Page PageID
	}
	TupleKey struct {
		Rel   RelationID
		Page  PageID
		Tuple TupleID
	}
)

// TxnStatus is the lifecycle state of a tracked transaction.
type TxnStatus uint8

const (
	StatusActive TxnStatus = iota
	StatusCommitted
	StatusAborted
)

func (s TxnStatus) String() string {
	switch s {
	case StatusActive:
		return "active"
	case StatusCommitted:
		return "committed"
	case StatusAborted:
		return "aborted"
	default:
		return "unknown"
	}
}

// Transaction is one SERIALIZABLE transaction tracked by the engine.
//
// The lock maps are existence sets: a key is present iff this transaction
// holds a SIREAD lock at that granularity. A coarser lock always covers finer
// ones, so the three sets for one transaction stay mutually consistent with
// the escalation rules at all times.
type Transaction struct {
	ID       uint64
	readOnly bool
	engine   *Engine // back-reference so snapshot accessors can lock state

	beginSeq uint64 // monotonic sequence assigned at registration
	endSeq   uint64 // commit/abort sequence; 0 while active
	status   TxnStatus

	safeSnapshot bool // READ ONLY DEFERRABLE that acquired a safe snapshot

	deferrableAttempts uint64 // snapshot take/re-take count while deferring

	// SIREAD lock existence sets (one entry per locked target).
	relLocks   map[RelationID]struct{}
	pageLocks  map[PageKey]struct{}
	tupleLocks map[TupleKey]struct{}

	// rw-antidependency adjacency.
	// inConflict:  edges reader -> this transaction
	// outConflict: edges this transaction -> later reader/writer
	inConflict  map[uint64]struct{}
	outConflict map[uint64]struct{}

	serialErr error // non-nil once internally selected for abort
}

// ReadOnly reports whether the transaction was started as READ ONLY.
func (t *Transaction) ReadOnly() bool {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.readOnly
}

// SafeSnapshot reports whether this read-only transaction holds a safe
// snapshot and therefore takes no SIREAD locks and cannot be aborted.
func (t *Transaction) SafeSnapshot() bool {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.safeSnapshot
}

// BeginSeq returns the monotonic registration sequence of the transaction.
func (t *Transaction) BeginSeq() uint64 {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.beginSeq
}

// EndSeq returns the commit/abort sequence, or 0 while the transaction is
// still active.
func (t *Transaction) EndSeq() uint64 {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.endSeq
}

// TxnStatus returns the current lifecycle status.
func (t *Transaction) TxnStatus() TxnStatus {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.status
}

// SerializationErr returns the serialization failure recorded for an
// internally aborted transaction, or nil.
func (t *Transaction) SerializationErr() error {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	return t.serialErr
}

// TupleLocks returns a snapshot copy of the tuple-level SIREAD locks held.
func (t *Transaction) TupleLocks() (out []TupleKey) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	out = make([]TupleKey, 0, len(t.tupleLocks))
	for k := range t.tupleLocks {
		out = append(out, k)
	}
	return out
}

// PageLocks returns a snapshot copy of the page-level SIREAD locks held.
func (t *Transaction) PageLocks() (out []PageKey) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	out = make([]PageKey, 0, len(t.pageLocks))
	for k := range t.pageLocks {
		out = append(out, k)
	}
	return out
}

// RelationLocks returns a snapshot copy of the relation-level SIREAD locks.
func (t *Transaction) RelationLocks() (out []RelationID) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	out = make([]RelationID, 0, len(t.relLocks))
	for k := range t.relLocks {
		out = append(out, k)
	}
	return out
}

// InConflicts returns a snapshot copy of incoming rw-edge peer ids.
func (t *Transaction) InConflicts() (out []uint64) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	out = make([]uint64, 0, len(t.inConflict))
	for id := range t.inConflict {
		out = append(out, id)
	}
	return out
}

// OutConflicts returns a snapshot copy of outgoing rw-edge peer ids.
func (t *Transaction) OutConflicts() (out []uint64) {
	t.engine.mu.Lock()
	defer t.engine.mu.Unlock()
	out = make([]uint64, 0, len(t.outConflict))
	for id := range t.outConflict {
		out = append(out, id)
	}
	return out
}

// Config tunes the lock-escalation thresholds.
type Config struct {
	// MaxTupleLocksPerPage folds a txn's tuple locks on one page into a
	// single page lock once their count strictly exceeds this value.
	MaxTupleLocksPerPage int
	// MaxPageLocksPerRel folds a txn's page locks on one relation into a
	// relation lock once their count strictly exceeds this value.
	MaxPageLocksPerRel int
}

// DefaultConfig mirrors PostgreSQL-scale conservative thresholds.
func DefaultConfig() Config {
	return Config{MaxTupleLocksPerPage: 16, MaxPageLocksPerRel: 128}
}

// Stats is a point-in-time engine counters snapshot.
type Stats struct {
	TupleLocks       int
	PageLocks        int
	RelationLocks    int
	ActiveTxns       int
	FinishedTxns     int // committed/aborted entries retained by the watermark
	Edges            int
	SxactGlobalXmin  uint64
	TupleEscalations int
	PageEscalations  int
	AbortedBySSI     int
}

// Engine is the concurrency-safe SSI predicate-lock engine.
type Engine struct {
	mu sync.Mutex
	cv *sync.Cond

	cfg Config

	txns    map[uint64]*Transaction
	nextID  uint64
	nextSeq uint64

	// Global SIREAD lock tables: target -> set of holder transactions.
	tupleLocks map[TupleKey]map[uint64]struct{}
	pageLocks  map[PageKey]map[uint64]struct{}
	relLocks   map[RelationID]map[uint64]struct{}

	// SxactGlobalXmin: smallest beginSeq among active transactions.
	xmin uint64

	tupleEscalations int
	pageEscalations  int
	abortedBySSI     int
}

// NewEngine constructs an engine with the supplied thresholds. Non-positive
// thresholds fall back to the defaults.
func NewEngine(cfg Config) *Engine {
	if cfg.MaxTupleLocksPerPage <= 0 {
		cfg.MaxTupleLocksPerPage = DefaultConfig().MaxTupleLocksPerPage
	}
	if cfg.MaxPageLocksPerRel <= 0 {
		cfg.MaxPageLocksPerRel = DefaultConfig().MaxPageLocksPerRel
	}
	e := &Engine{
		cfg:        cfg,
		txns:       make(map[uint64]*Transaction),
		tupleLocks: make(map[TupleKey]map[uint64]struct{}),
		pageLocks:  make(map[PageKey]map[uint64]struct{}),
		relLocks:   make(map[RelationID]map[uint64]struct{}),
	}
	e.cv = sync.NewCond(&e.mu)
	return e
}

// SxactGlobalXmin returns the current oldest-active-transaction watermark.
func (e *Engine) SxactGlobalXmin() uint64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.xmin
}

// Stats returns a counters snapshot, primarily for tests and observability.
func (e *Engine) Stats() Stats {
	e.mu.Lock()
	defer e.mu.Unlock()
	s := Stats{
		TupleLocks:       len(e.tupleLocks),
		PageLocks:        len(e.pageLocks),
		RelationLocks:    len(e.relLocks),
		Edges:            e.countEdgesLocked(),
		SxactGlobalXmin:  e.xmin,
		TupleEscalations: e.tupleEscalations,
		PageEscalations:  e.pageEscalations,
		AbortedBySSI:     e.abortedBySSI,
	}
	for _, t := range e.txns {
		if t.status == StatusActive {
			s.ActiveTxns++
		} else {
			s.FinishedTxns++
		}
	}
	return s
}

func (e *Engine) countEdgesLocked() int {
	n := 0
	for _, t := range e.txns {
		n += len(t.outConflict)
	}
	return n
}

func (e *Engine) newTransactionLocked(readOnly bool) *Transaction {
	e.nextID++
	e.nextSeq++
	t := &Transaction{
		ID:          e.nextID,
		readOnly:    readOnly,
		engine:      e,
		beginSeq:    e.nextSeq,
		status:      StatusActive,
		relLocks:    make(map[RelationID]struct{}),
		pageLocks:   make(map[PageKey]struct{}),
		tupleLocks:  make(map[TupleKey]struct{}),
		inConflict:  make(map[uint64]struct{}),
		outConflict: make(map[uint64]struct{}),
	}
	e.txns[t.ID] = t
	e.recomputeXminLocked()
	return t
}

// Begin starts a read-write SERIALIZABLE transaction.
func (e *Engine) Begin() *Transaction {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.newTransactionLocked(false)
}

// BeginReadOnly starts a non-deferrable read-only SERIALIZABLE transaction.
// It still acquires SIREAD locks and participates in danger detection.
func (e *Engine) BeginReadOnly() *Transaction {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.newTransactionLocked(true)
}

// recomputeXminLocked recalculates SxactGlobalXmin as the smallest beginSeq
// of any active transaction; with no active transactions the watermark moves
// past every allocated sequence so all retained state becomes reclaimable.
func (e *Engine) recomputeXminLocked() {
	min := uint64(0)
	for _, t := range e.txns {
		if t.status != StatusActive {
			continue
		}
		if min == 0 || t.beginSeq < min {
			min = t.beginSeq
		}
	}
	if min == 0 {
		min = e.nextSeq + 1
	}
	e.xmin = min
}

// concurrentLocked reports whether an rw edge may exist between two
// transactions. Two active transactions always overlap. A finished
// transaction whose endSeq is still at or above SxactGlobalXmin has not been
// reclaimed precisely because at least one active transaction (the xmin
// holder, or a later one) is concurrent with it, so it must keep producing
// conflicts for any active writer. Finished transactions below the watermark
// are by definition non-concurrent with every survivor.
func (e *Engine) concurrentLocked(a, b *Transaction) bool {
	if a.status == StatusActive && b.status == StatusActive {
		return true
	}
	finished, active := a, b
	if b.status != StatusActive {
		finished, active = b, a
	}
	if finished.status == StatusActive {
		return true // both active, handled above; defensive
	}
	if active.status != StatusActive {
		return false
	}
	return finished.endSeq >= e.xmin
}

// CheckInvariants validates internal consistency; meant for tests.
func (e *Engine) CheckInvariants() error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.checkInvariantsLocked()
}
