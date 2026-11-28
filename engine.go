package mvcc

import (
	"sort"
	"sync"
)

// DB is an in-memory MVCC store with SSI conflict detection. A single DB is safe
// for concurrent use by multiple goroutines.
type DB struct {
	mu sync.Mutex

	nextXID    TxnID
	commitSeq  uint64
	data       map[string]*row
	active     map[TxnID]*Txn
	txns       map[TxnID]*Txn
	writeLocks map[string]TxnID
	writers    map[string]map[TxnID]struct{}
	closed     bool
}

// Engine is an alias for DB.
type Engine = DB

// Store is an alias for DB.
type Store = DB

type row struct {
	versions []*version
}

type version struct {
	value     any
	deleted   bool
	creator   TxnID
	commitSeq uint64
}

// Txn is a transaction. Its methods are safe to call from multiple goroutines;
// the engine serializes each operation internally.
type Txn struct {
	db       *DB
	ID       TxnID
	Snapshot Snapshot

	state        TxnStatus
	commitSeq    uint64
	committing   bool
	terminalErr  error
	declaredRO   bool
	writes       map[string]struct{}
	versions     []*version
	inConflicts  map[TxnID]struct{}
	outConflicts map[TxnID]struct{}
	locks        []SIREADLock
}

// Transaction is an alias for Txn.
type Transaction = Txn

// Tx is an alias for Txn.
type Tx = Txn

// TxnOptions controls transaction creation.
type TxnOptions struct {
	// ReadOnly rejects all writes. SSI can also infer read-only transactions
	// from the absence of writes, so this flag is optional.
	ReadOnly bool
}

// NewDB creates an empty database.
func NewDB() *DB {
	return &DB{
		nextXID:    1,
		data:       make(map[string]*row),
		active:     make(map[TxnID]*Txn),
		txns:       make(map[TxnID]*Txn),
		writeLocks: make(map[string]TxnID),
		writers:    make(map[string]map[TxnID]struct{}),
	}
}

// New is an alias for NewDB.
func New() *DB { return NewDB() }

// NewEngine is an alias for NewDB.
func NewEngine() *DB { return NewDB() }

// NewStore is an alias for NewDB.
func NewStore() *DB { return NewDB() }

// Open creates an empty database. It is provided for API familiarity; this
// implementation does not have a persistent backing store.
func Open() *DB { return NewDB() }

// Begin starts a read/write transaction. It returns nil if the database has
// already been closed.
func (db *DB) Begin() *Txn {
	tx, _ := db.BeginTx()
	return tx
}

// BeginTx starts a read/write transaction.
func (db *DB) BeginTx() (*Txn, error) {
	return db.begin(TxnOptions{})
}

// BeginSerializable starts a transaction. Every transaction in this package uses
// SSI, so it is equivalent to Begin.
func (db *DB) BeginSerializable() *Txn { return db.Begin() }

// BeginReadOnly starts a transaction that rejects writes.
func (db *DB) BeginReadOnly() *Txn {
	tx, _ := db.BeginWithOptions(TxnOptions{ReadOnly: true})
	return tx
}

// BeginWithOptions starts a transaction with explicit options.
func (db *DB) BeginWithOptions(opts TxnOptions) (*Txn, error) {
	return db.begin(opts)
}

func (db *DB) begin(opts TxnOptions) (*Txn, error) {
	db.mu.Lock()
	defer db.mu.Unlock()

	if db.closed {
		return nil, ErrClosed
	}
	db.gcLocked()

	id := db.nextXID
	db.nextXID++

	xmin := id
	activeIDs := make([]TxnID, 0, len(db.active))
	for activeID := range db.active {
		activeIDs = append(activeIDs, activeID)
		if activeID < xmin {
			xmin = activeID
		}
	}
	sort.Slice(activeIDs, func(i, j int) bool { return activeIDs[i] < activeIDs[j] })
	activeSet := make(map[TxnID]struct{}, len(activeIDs))
	for _, activeID := range activeIDs {
		activeSet[activeID] = struct{}{}
	}

	tx := &Txn{
		db: db,
		ID: id,
		Snapshot: Snapshot{
			XMin:         xmin,
			XMax:         db.nextXID,
			Active:       activeSet,
			ActiveIDs:    activeIDs,
			MaxCommitSeq: db.commitSeq,
		},
		state:        StatusActive,
		declaredRO:   opts.ReadOnly,
		writes:       make(map[string]struct{}),
		inConflicts:  make(map[TxnID]struct{}),
		outConflicts: make(map[TxnID]struct{}),
	}
	db.active[id] = tx
	db.txns[id] = tx
	return tx, nil
}

// Close aborts all active transactions and closes the database.
func (db *DB) Close() error {
	db.mu.Lock()
	defer db.mu.Unlock()
	if db.closed {
		return nil
	}
	db.closed = true
	for _, tx := range db.active {
		db.abortLocked(tx, ErrClosed)
	}
	db.gcLocked()
	return nil
}

// Commit validates the transaction, makes its versions visible, and retains its
// SIREAD locks for as long as an older snapshot is active. A transaction which
// is the pivot or T1 of a dangerous structure may return
// ErrSerializationFailure instead.
func (tx *Txn) Commit() error {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	if db.closed {
		return ErrClosed
	}
	if tx.state != StatusActive {
		return tx.terminalErrorOrStateLocked()
	}

	tx.committing = true
	tx.commitSeq = db.commitSeq + 1

	if err := db.resolveDangerousLocked(tx); err != nil {
		tx.committing = false
		tx.commitSeq = 0
		if tx.state == StatusActive {
			db.abortLocked(tx, ErrSerializationFailure)
		}
		return ErrSerializationFailure
	}
	if tx.state != StatusActive {
		tx.committing = false
		tx.commitSeq = 0
		return ErrSerializationFailure
	}

	for _, v := range tx.versions {
		v.commitSeq = tx.commitSeq
	}
	for key := range tx.writes {
		if db.writeLocks[key] == tx.ID {
			delete(db.writeLocks, key)
		}
	}

	tx.state = StatusCommitted
	tx.committing = false
	db.commitSeq = tx.commitSeq
	delete(db.active, tx.ID)
	db.gcLocked()
	return nil
}

// Abort rolls back the transaction. It is safe to call Abort after the
// transaction was already aborted by SSI.
func (tx *Txn) Abort() error {
	db := tx.db
	db.mu.Lock()
	defer db.mu.Unlock()

	switch tx.state {
	case StatusAborted:
		return nil
	case StatusCommitted:
		return ErrTransactionCommitted
	default:
		db.abortLocked(tx, ErrTransactionAborted)
		return nil
	}
}

// Rollback is an alias for Abort.
func (tx *Txn) Rollback() error { return tx.Abort() }

// Status returns the current lifecycle state.
func (tx *Txn) Status() TxnStatus {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return tx.state
}

// CommitSeq returns the commit sequence assigned to a committed transaction, or
// zero for active/aborted transactions.
func (tx *Txn) CommitSeq() uint64 {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return tx.commitSeq
}

// ReadOnly reports whether the transaction has not performed any write. A
// transaction created with BeginReadOnly is always read-only.
func (tx *Txn) ReadOnly() bool {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return tx.declaredRO || len(tx.writes) == 0
}

// Err returns the error that terminated the transaction, if any.
func (tx *Txn) Err() error {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return tx.terminalErr
}

// IDValue returns the transaction identifier. It complements the exported ID
// field for code that prefers accessor methods.
func (tx *Txn) IDValue() TxnID { return tx.ID }

// InConflicts returns the transactions with an rw edge into this transaction.
func (tx *Txn) InConflicts() []TxnID {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return sortedTxnIDs(tx.inConflicts)
}

// OutConflicts returns the transactions this transaction has an rw edge into.
func (tx *Txn) OutConflicts() []TxnID {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return sortedTxnIDs(tx.outConflicts)
}

// SIREADLocks returns a copy of the transaction's predicate read locks.
func (tx *Txn) SIREADLocks() []SIREADLock {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return append([]SIREADLock(nil), tx.locks...)
}

// WriteKeys returns the keys written by the transaction, sorted.
func (tx *Txn) WriteKeys() []string {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	keys := make([]string, 0, len(tx.writes))
	for key := range tx.writes {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}

// Info returns an immutable diagnostic snapshot of the transaction.
func (tx *Txn) Info() TxnInfo {
	tx.db.mu.Lock()
	defer tx.db.mu.Unlock()
	return tx.infoLocked()
}

func (tx *Txn) infoLocked() TxnInfo {
	keys := make([]string, 0, len(tx.writes))
	for key := range tx.writes {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return TxnInfo{
		ID:           tx.ID,
		Status:       tx.state,
		ReadOnly:     tx.declaredRO || len(tx.writes) == 0,
		CommitSeq:    tx.commitSeq,
		Snapshot:     tx.Snapshot.Clone(),
		InConflicts:  sortedTxnIDs(tx.inConflicts),
		OutConflicts: sortedTxnIDs(tx.outConflicts),
		SIREADLocks:  append([]SIREADLock(nil), tx.locks...),
		WriteKeys:    keys,
		Err:          tx.terminalErr,
	}
}

func (tx *Txn) terminalErrorOrStateLocked() error {
	if tx.terminalErr != nil {
		return tx.terminalErr
	}
	switch tx.state {
	case StatusCommitted:
		return ErrTransactionCommitted
	case StatusAborted:
		return ErrTransactionAborted
	default:
		return nil
	}
}

func (db *DB) abortLocked(tx *Txn, cause error) {
	if tx == nil || tx.state != StatusActive {
		return
	}
	tx.state = StatusAborted
	tx.terminalErr = cause
	tx.committing = false
	tx.commitSeq = 0
	db.rollbackVersionsLocked(tx)

	for key := range tx.writes {
		if db.writeLocks[key] == tx.ID {
			delete(db.writeLocks, key)
		}
		db.removeWriterLocked(key, tx.ID)
	}
	tx.locks = nil
	delete(db.active, tx.ID)

	for _, other := range db.txns {
		if other.ID == tx.ID {
			continue
		}
		delete(other.inConflicts, tx.ID)
		delete(other.outConflicts, tx.ID)
	}
	tx.inConflicts = make(map[TxnID]struct{})
	tx.outConflicts = make(map[TxnID]struct{})
	db.gcLocked()
}

func (db *DB) rollbackVersionsLocked(tx *Txn) {
	for key := range tx.writes {
		r := db.data[key]
		if r == nil {
			continue
		}
		kept := r.versions[:0]
		for _, v := range r.versions {
			if v.creator != tx.ID {
				kept = append(kept, v)
			}
		}
		r.versions = kept
		if len(r.versions) == 0 {
			delete(db.data, key)
		}
	}
	tx.versions = nil
}

func (db *DB) removeWriterLocked(key string, id TxnID) {
	set := db.writers[key]
	if set == nil {
		return
	}
	delete(set, id)
	if len(set) == 0 {
		delete(db.writers, key)
	}
}

// GC performs safe predicate-lock and conflict-edge garbage collection.
func (db *DB) GC() GCStats {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.gcLocked()
}

// Vacuum is an alias for GC.
func (db *DB) Vacuum() GCStats { return db.GC() }

// GCStats reports what a garbage collection pass retained or removed.
type GCStats struct {
	TransactionsScanned int
	LocksRemoved        int
	EdgesRemoved        int
	SafeSnapshotSeq     uint64
}

func (db *DB) gcLocked() GCStats {
	stats := GCStats{
		TransactionsScanned: len(db.txns),
		SafeSnapshotSeq:     db.safeSnapshotSeqLocked(),
	}

	for _, tx := range db.txns {
		if tx.state != StatusCommitted {
			continue
		}
		safe := true
		for _, active := range db.active {
			if active.Snapshot.MaxCommitSeq < tx.commitSeq {
				safe = false
				break
			}
		}
		if !safe {
			continue
		}

		stats.LocksRemoved += len(tx.locks)
		tx.locks = nil

		for id := range tx.inConflicts {
			if other := db.txns[id]; other != nil {
				if _, ok := other.outConflicts[tx.ID]; ok {
					delete(other.outConflicts, tx.ID)
					stats.EdgesRemoved++
				}
			}
		}
		for id := range tx.outConflicts {
			if other := db.txns[id]; other != nil {
				if _, ok := other.inConflicts[tx.ID]; ok {
					delete(other.inConflicts, tx.ID)
					stats.EdgesRemoved++
				}
			}
		}
		tx.inConflicts = make(map[TxnID]struct{})
		tx.outConflicts = make(map[TxnID]struct{})

		for key := range tx.writes {
			db.removeWriterLocked(key, tx.ID)
		}
	}
	return stats
}

func (db *DB) safeSnapshotSeqLocked() uint64 {
	safe := db.commitSeq
	first := true
	for _, tx := range db.active {
		if first || tx.Snapshot.MaxCommitSeq < safe {
			safe = tx.Snapshot.MaxCommitSeq
			first = false
		}
	}
	return safe
}

// SafeSnapshotSeq returns the latest commit sequence visible to every active
// snapshot. It advances as old snapshots end, allowing predicate lock GC.
func (db *DB) SafeSnapshotSeq() uint64 {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.safeSnapshotSeqLocked()
}

// OldestActiveXID returns the smallest active transaction ID, or zero when no
// transaction is active.
func (db *DB) OldestActiveXID() TxnID {
	db.mu.Lock()
	defer db.mu.Unlock()
	var oldest TxnID
	for id := range db.active {
		if oldest == 0 || id < oldest {
			oldest = id
		}
	}
	return oldest
}

// Stats returns a point-in-time engine summary.
func (db *DB) Stats() Stats {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.statsLocked()
}

func (db *DB) statsLocked() Stats {
	stats := Stats{
		ActiveTransactions:    len(db.active),
		Rows:                  len(db.data),
		CommitSeq:             db.commitSeq,
		SafeSnapshotSeq:       db.safeSnapshotSeqLocked(),
		CommittedTransactions: 0,
		AbortedTransactions:   0,
	}
	for _, tx := range db.txns {
		switch tx.state {
		case StatusCommitted:
			stats.CommittedTransactions++
		case StatusAborted:
			stats.AbortedTransactions++
		}
		stats.SIREADLocks += len(tx.locks)
		stats.ConflictEdges += len(tx.outConflicts)
	}
	for _, r := range db.data {
		stats.Versions += len(r.versions)
	}
	return stats
}

// SIREADLockCount returns the number of retained predicate locks, including
// locks held by committed transactions that still have an older active snapshot.
func (db *DB) SIREADLockCount() int {
	db.mu.Lock()
	defer db.mu.Unlock()
	count := 0
	for _, tx := range db.txns {
		count += len(tx.locks)
	}
	return count
}

// ConflictEdgeCount returns the number of retained directed rw edges.
func (db *DB) ConflictEdgeCount() int {
	db.mu.Lock()
	defer db.mu.Unlock()
	count := 0
	for _, tx := range db.txns {
		count += len(tx.outConflicts)
	}
	return count
}

// TxInfo returns diagnostics for id.
func (db *DB) TxInfo(id TxnID) (TxnInfo, bool) {
	db.mu.Lock()
	defer db.mu.Unlock()
	tx := db.txns[id]
	if tx == nil {
		return TxnInfo{}, false
	}
	return tx.infoLocked(), true
}

// Conflicts returns copies of the incoming and outgoing rw sets.
func (db *DB) Conflicts(id TxnID) (incoming, outgoing []TxnID, ok bool) {
	db.mu.Lock()
	defer db.mu.Unlock()
	tx := db.txns[id]
	if tx == nil {
		return nil, nil, false
	}
	return sortedTxnIDs(tx.inConflicts), sortedTxnIDs(tx.outConflicts), true
}

func (db *DB) ensureOpenLocked() error {
	if db.closed {
		return ErrClosed
	}
	return nil
}

func (db *DB) recordWriterLocked(key string, id TxnID) {
	set := db.writers[key]
	if set == nil {
		set = make(map[TxnID]struct{})
		db.writers[key] = set
	}
	set[id] = struct{}{}
}

func (db *DB) txnsByIDLocked() []*Txn {
	ids := make([]TxnID, 0, len(db.txns))
	for id := range db.txns {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	txns := make([]*Txn, len(ids))
	for i, id := range ids {
		txns[i] = db.txns[id]
	}
	return txns
}

func cloneValue(v any) any {
	if b, ok := v.([]byte); ok {
		return append([]byte(nil), b...)
	}
	return v
}
