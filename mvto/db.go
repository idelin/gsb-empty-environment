package mvto

import (
	"sort"
	"sync"
)

// DB is an in-memory MVTO database. Its zero value is not usable; call New.
type DB struct {
	mu   sync.Mutex
	cond *sync.Cond

	nextSequence Timestamp
	active       map[*Transaction]struct{}
	items        map[string]*itemState
	waitFor      map[*Transaction]*Transaction

	stats counters
}

type counters struct {
	begun     int
	committed int
	aborted   int
	reads     int
	writes    int
	readWaits int
	deadlocks int
	gcRuns    int
	gcFreed   int
}

// New creates an empty database.
func New() *DB {
	db := &DB{
		active:  make(map[*Transaction]struct{}),
		items:   make(map[string]*itemState),
		waitFor: make(map[*Transaction]*Transaction),
	}
	db.cond = sync.NewCond(&db.mu)
	return db
}

// NewDB is an alias for New.
func NewDB() *DB {
	return New()
}

// Begin starts a read-write transaction.
func (db *DB) Begin() *Transaction {
	return db.begin(false)
}

// BeginReadOnly starts a transaction that may only read. Read-only
// transactions participate in timestamp ordering and wait for uncommitted
// writers, but are never chosen as MVTO conflict victims.
func (db *DB) BeginReadOnly() *Transaction {
	return db.begin(true)
}

// BeginTx is the error-returning form of Begin.
func (db *DB) BeginTx() (*Transaction, error) {
	return db.Begin(), nil
}

func (db *DB) begin(readOnly bool) *Transaction {
	db.mu.Lock()
	defer db.mu.Unlock()

	db.nextSequence++
	ts := db.nextSequence
	t := &Transaction{
		db:       db,
		id:       TransactionID(ts),
		ts:       ts,
		readOnly: readOnly,
		state:    StatusActive,
	}
	db.active[t] = struct{}{}
	db.stats.begun++
	return t
}

// abortLocked converts t to the aborted state, removes its writes, withdraws
// its RTS contributions, and dereferences it from the wait graph. Calling it
// with already-committed or already-aborted transactions is harmless.
func (db *DB) abortLocked(t *Transaction, cause error) {
	if t.state == StatusCommitted || t.state == StatusAborted {
		return
	}
	if cause == nil {
		cause = ErrAborted
	}
	t.state = StatusAborted
	t.abortErr = cause
	t.db.stats.aborted++

	for key, v := range t.writes {
		it := db.items[key]
		if it == nil {
			continue
		}
		if it.remove(v) && len(it.versions) == 0 {
			delete(db.items, key)
		}
	}
	t.writes = nil

	for v := range t.reads {
		v.removeReader(t)
	}
	t.reads = nil

	db.leaveWaitGraphLocked(t)
	delete(db.active, t)
	db.cond.Broadcast()
}

// Versions returns a snapshot of key's version chain in ascending WTS order.
// The returned values are shallow copies; callers own the slice.
func (db *DB) Versions(key string) []VersionInfo {
	db.mu.Lock()
	defer db.mu.Unlock()

	it := db.items[key]
	if it == nil {
		return nil
	}
	out := make([]VersionInfo, len(it.versions))
	for i, v := range it.versions {
		out[i] = v.info()
	}
	return out
}

// WaitEdges returns a snapshot of the current wait-for graph.
func (db *DB) WaitEdges() []WaitEdge {
	db.mu.Lock()
	defer db.mu.Unlock()

	out := make([]WaitEdge, 0, len(db.waitFor))
	for waiter, blocker := range db.waitFor {
		out = append(out, WaitEdge{Waiter: waiter.id, WaitingFor: blocker.id})
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Waiter != out[j].Waiter {
			return out[i].Waiter < out[j].Waiter
		}
		return out[i].WaitingFor < out[j].WaitingFor
	})
	return out
}

// Stats returns a consistent snapshot of engine counters.
func (db *DB) Stats() Stats {
	db.mu.Lock()
	defer db.mu.Unlock()

	versions := 0
	for _, it := range db.items {
		versions += len(it.versions)
	}
	return Stats{
		TransactionsBegun:     db.stats.begun,
		TransactionsCommitted: db.stats.committed,
		TransactionsAborted:   db.stats.aborted,
		Reads:                 db.stats.reads,
		Writes:                db.stats.writes,
		ReadWaits:             db.stats.readWaits,
		Deadlocks:             db.stats.deadlocks,
		GCRuns:                db.stats.gcRuns,
		VersionsPruned:        db.stats.gcFreed,
		LiveTransactions:      len(db.active),
		LiveVersions:          versions,
		Keys:                  len(db.items),
	}
}
