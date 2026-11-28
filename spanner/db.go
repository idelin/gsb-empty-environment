package spanner

import (
	"hash/fnv"
	"sort"
	"sync"
	"sync/atomic"
)

// Decision is the coordinator's durable 2PC decision for a transaction.
type Decision int

const (
	DecisionNone Decision = iota
	DecisionCommit
	DecisionAbort
)

// CoordEntry is one durable coordinator log record.
type CoordEntry struct {
	TxnID        uint64
	Participants []string
	Decision     Decision
	CommitTS     int64
	Done         bool
}

// CoordLog is the coordinator's durable log. It survives coordinator crashes
// and drives recovery of in-doubt transactions.
type CoordLog struct {
	mu      sync.Mutex
	entries map[uint64]*CoordEntry
}

func NewCoordLog() *CoordLog {
	return &CoordLog{entries: make(map[uint64]*CoordEntry)}
}

// LogPrepare durably records the participant set before any Prepare is sent.
func (l *CoordLog) LogPrepare(txnID uint64, participants []string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.entries[txnID] = &CoordEntry{
		TxnID:        txnID,
		Participants: append([]string(nil), participants...),
	}
}

// LogCommit durably records the commit decision before Commit Wait and
// before any Commit is broadcast.
func (l *CoordLog) LogCommit(txnID uint64, commitTS int64) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if e, ok := l.entries[txnID]; ok {
		e.Decision = DecisionCommit
		e.CommitTS = commitTS
	}
}

// LogAbort durably records an abort decision.
func (l *CoordLog) LogAbort(txnID uint64) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if e, ok := l.entries[txnID]; ok && e.Decision == DecisionNone {
		e.Decision = DecisionAbort
	}
}

// MarkDone marks a log entry fully resolved.
func (l *CoordLog) MarkDone(txnID uint64) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if e, ok := l.entries[txnID]; ok {
		e.Done = true
	}
}

// Pending returns unresolved log entries in transaction ID order.
func (l *CoordLog) Pending() []CoordEntry {
	l.mu.Lock()
	defer l.mu.Unlock()
	var out []CoordEntry
	for _, e := range l.entries {
		if !e.Done {
			out = append(out, *e)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].TxnID < out[j].TxnID })
	return out
}

// Hooks are fault-injection/observability points used by tests.
type Hooks struct {
	// AfterPrepare runs after every participant has prepared, before the
	// commit decision is computed.
	AfterPrepare func(txnID uint64)
	// AfterCommitDecision runs after the commit decision is durable in the
	// coordinator log, before Commit Wait and the Commit broadcast.
	AfterCommitDecision func(txnID uint64)
}

// DB is the transaction coordinator: it routes keys to shards, runs the
// single-shard fast path and the cross-shard 2PC protocol, and recovers
// in-doubt transactions after a crash.
type DB struct {
	clock    Clock
	coordLog *CoordLog

	// Route maps a key to its shard ID. Replaceable; defaults to a stable
	// FNV hash over the registered shards.
	Route func(key string) string
	// Hooks holds fault-injection points (may be set before use).
	Hooks Hooks

	mu      sync.Mutex
	shards  map[string]*Shard
	fates   *fateRegistry
	nextTxn uint64
	crashed bool
}

func NewDB(clock Clock, coordLog *CoordLog) *DB {
	db := &DB{
		clock:    clock,
		coordLog: coordLog,
		shards:   make(map[string]*Shard),
		fates:    newFateRegistry(),
	}
	db.Route = db.defaultRoute
	return db
}

// AddShard registers (or replaces, e.g. after a restart) a shard.
func (db *DB) AddShard(s *Shard) {
	s.setFates(db.fates)
	db.mu.Lock()
	defer db.mu.Unlock()
	db.shards[s.ID()] = s
}

// Shard returns the registered shard with the given ID, or nil.
func (db *DB) Shard(id string) *Shard {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.shards[id]
}

// Crash simulates a coordinator crash: in-flight commits observe it at the
// next hook/checkpoint and all new commits fail until Recover.
func (db *DB) Crash() {
	db.mu.Lock()
	defer db.mu.Unlock()
	db.crashed = true
}

func (db *DB) isCrashed() bool {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.crashed
}

func (db *DB) defaultRoute(key string) string {
	db.mu.Lock()
	ids := make([]string, 0, len(db.shards))
	for id := range db.shards {
		ids = append(ids, id)
	}
	db.mu.Unlock()
	sort.Strings(ids)
	h := fnv.New32a()
	h.Write([]byte(key))
	return ids[int(h.Sum32())%len(ids)]
}

// Begin starts a new read-write transaction. Transaction IDs are issued in
// start order and double as Wound-Wait priorities (smaller is older).
func (db *DB) Begin() *Txn {
	db.mu.Lock()
	defer db.mu.Unlock()
	db.nextTxn++
	return &Txn{
		id:       db.nextTxn,
		db:       db,
		involved: make(map[string]bool),
		writes:   make(map[string]map[string]string),
	}
}

// SnapshotRead performs a lock-free snapshot read at sRead across the shards
// owning the given keys. It blocks until every involved shard's t_safe
// advances past sRead.
func (db *DB) SnapshotRead(sRead int64, keys ...string) map[string]string {
	byShard := make(map[string][]string)
	for _, k := range keys {
		sid := db.Route(k)
		byShard[sid] = append(byShard[sid], k)
	}
	out := make(map[string]string, len(keys))
	for sid, ks := range byShard {
		for k, v := range db.Shard(sid).SnapshotRead(sRead, ks) {
			out[k] = v
		}
	}
	return out
}

// Recover resolves every in-doubt transaction recorded in the coordinator
// log: commit decisions are re-broadcast (idempotently) after Commit Wait,
// transactions with no commit decision are aborted. It also clears the
// crashed flag, bringing the coordinator back to service.
func (db *DB) Recover() error {
	for _, e := range db.coordLog.Pending() {
		switch e.Decision {
		case DecisionCommit:
			db.clock.WaitUntil(e.CommitTS)
			for _, sid := range e.Participants {
				if err := db.Shard(sid).Commit(e.TxnID, e.CommitTS); err != nil {
					return err
				}
			}
		default: // DecisionNone or DecisionAbort
			for _, sid := range e.Participants {
				if err := db.Shard(sid).Abort(e.TxnID); err != nil {
					return err
				}
			}
		}
		db.coordLog.MarkDone(e.TxnID)
	}
	db.mu.Lock()
	db.crashed = false
	db.mu.Unlock()
	return nil
}

// Txn is a client read-write transaction handle.
type Txn struct {
	id uint64
	db *DB

	mu       sync.Mutex
	involved map[string]bool              // shards holding any of our locks
	writes   map[string]map[string]string // shard ID -> key -> value
	state    atomic.Int32
}

// ID returns the transaction ID (also its Wound-Wait priority).
func (t *Txn) ID() uint64 { return t.id }

// Get reads key inside the transaction, taking a read lock. Writes buffered
// by the same transaction are visible (read-your-writes).
func (t *Txn) Get(key string) (string, bool, error) {
	if t.state.Load() != stateActive {
		return "", false, ErrTxnFinished
	}
	sid := t.db.Route(key)
	t.mu.Lock()
	if ws, ok := t.writes[sid]; ok {
		if v, ok := ws[key]; ok {
			t.mu.Unlock()
			return v, true, nil
		}
	}
	t.involved[sid] = true
	t.mu.Unlock()
	shard := t.db.Shard(sid)
	if shard == nil {
		return "", false, ErrUnknownShard
	}
	return shard.readForTxn(t.id, key)
}

// Set buffers a write and eagerly acquires the write lock on the owning
// shard (Wound-Wait applies).
func (t *Txn) Set(key, value string) error {
	if t.state.Load() != stateActive {
		return ErrTxnFinished
	}
	sid := t.db.Route(key)
	shard := t.db.Shard(sid)
	if shard == nil {
		return ErrUnknownShard
	}
	if err := shard.writeForTxn(t.id, key); err != nil {
		return err
	}
	t.mu.Lock()
	t.involved[sid] = true
	if t.writes[sid] == nil {
		t.writes[sid] = make(map[string]string)
	}
	t.writes[sid][key] = value
	t.mu.Unlock()
	return nil
}

// Commit commits the transaction. Single-shard transactions take the fast
// path; multi-shard transactions run two-phase commit. In both cases the
// coordinator performs Commit Wait (TT.now().Earliest > s_commit) before
// locks are released and success is returned to the client.
func (t *Txn) Commit() error {
	if !t.state.CompareAndSwap(stateActive, stateCommitted) {
		if t.state.Load() == stateAborted {
			return ErrTxnAborted
		}
		return ErrTxnFinished
	}
	db := t.db
	if db.isCrashed() {
		return ErrCoordinatorCrash
	}
	t.mu.Lock()
	writeShards := make([]string, 0, len(t.writes))
	for sid := range t.writes {
		writeShards = append(writeShards, sid)
	}
	sort.Strings(writeShards)
	writes := make(map[string]map[string]string, len(t.writes))
	for sid, ws := range t.writes {
		writes[sid] = copyWrites(ws)
	}
	involved := make([]string, 0, len(t.involved))
	for sid := range t.involved {
		involved = append(involved, sid)
	}
	t.mu.Unlock()

	releaseReadOnly := func(except string) {
		for _, sid := range involved {
			if sid != except && t.writes[sid] == nil {
				db.Shard(sid).forget(t.id)
			}
		}
	}

	switch len(writeShards) {
	case 0:
		// Read-only transaction executed under locks: just release them.
		releaseReadOnly("")
		return nil
	case 1:
		sid := writeShards[0]
		_, err := db.Shard(sid).CommitSingle(t.id, writes[sid])
		releaseReadOnly(sid)
		return err
	}

	// Cross-shard two-phase commit.
	db.coordLog.LogPrepare(t.id, writeShards)
	prepares := make(map[string]int64, len(writeShards))
	for _, sid := range writeShards {
		sPrepare, err := db.Shard(sid).Prepare(t.id, writes[sid])
		if err != nil {
			db.coordLog.LogAbort(t.id)
			for _, pid := range writeShards {
				db.Shard(pid).Abort(t.id)
			}
			releaseReadOnly("")
			return err
		}
		prepares[sid] = sPrepare
	}
	if db.Hooks.AfterPrepare != nil {
		db.Hooks.AfterPrepare(t.id)
	}
	if db.isCrashed() {
		return ErrCoordinatorCrash
	}

	// s_commit >= max(all s_prepare, TT.now().Latest, s_coord_max + 1).
	sCommit := db.clock.Now().Latest
	for _, sPrepare := range prepares {
		if sPrepare > sCommit {
			sCommit = sPrepare
		}
	}
	if coordMax := db.Shard(writeShards[0]).SMax() + 1; coordMax > sCommit {
		sCommit = coordMax
	}
	db.coordLog.LogCommit(t.id, sCommit)
	if db.Hooks.AfterCommitDecision != nil {
		db.Hooks.AfterCommitDecision(t.id)
	}
	if db.isCrashed() {
		return ErrCoordinatorCrash
	}

	// Commit Wait: locks stay held and the client is not acknowledged
	// until TT.now().Earliest > s_commit.
	db.clock.WaitUntil(sCommit)

	for _, sid := range writeShards {
		if err := db.Shard(sid).Commit(t.id, sCommit); err != nil {
			return err
		}
	}
	db.coordLog.MarkDone(t.id)
	releaseReadOnly("")
	return nil
}

// Abort aborts the transaction on every involved shard (idempotently).
func (t *Txn) Abort() error {
	if !t.state.CompareAndSwap(stateActive, stateAborted) {
		return ErrTxnFinished
	}
	t.mu.Lock()
	involved := make([]string, 0, len(t.involved))
	for sid := range t.involved {
		involved = append(involved, sid)
	}
	t.mu.Unlock()
	for _, sid := range involved {
		t.db.Shard(sid).Abort(t.id)
	}
	return nil
}
