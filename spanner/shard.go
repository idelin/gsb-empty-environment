package spanner

import (
	"math"
	"sync"
	"sync/atomic"
)

// txnFate is the cross-shard abort signal of one transaction: a wound or
// abort on any shard must interrupt that transaction's lock waits on every
// other shard.
type txnFate struct {
	aborted atomic.Bool
	ch      chan struct{}
}

func (f *txnFate) abort() {
	if f.aborted.CompareAndSwap(false, true) {
		close(f.ch)
	}
}

// fateRegistry maps transaction IDs to their shared fate. All shards of a
// DB share one registry.
type fateRegistry struct {
	mu    sync.Mutex
	fates map[uint64]*txnFate
}

func newFateRegistry() *fateRegistry {
	return &fateRegistry{fates: make(map[uint64]*txnFate)}
}

func (r *fateRegistry) fate(id uint64) *txnFate {
	r.mu.Lock()
	defer r.mu.Unlock()
	f, ok := r.fates[id]
	if !ok {
		f = &txnFate{ch: make(chan struct{})}
		r.fates[id] = f
	}
	return f
}

// shardTxn is a participant-side transaction record.
type shardTxn struct {
	id        uint64
	state     atomic.Int32 // stateActive / statePrepared / stateCommitted / stateAborted
	writes    map[string]string
	prepareTS int64
	commitTS  int64
	fate      *txnFate
}

func newShardTxn(id uint64, fate *txnFate) *shardTxn {
	st := &shardTxn{id: id, writes: make(map[string]string), fate: fate}
	st.state.Store(stateActive)
	return st
}

// isAborted reports whether this transaction is aborted locally or was
// wounded/aborted on any other shard.
func (st *shardTxn) isAborted() bool {
	return st.state.Load() == stateAborted || st.fate.aborted.Load()
}

// wound aborts an active transaction (Wound-Wait). Prepared or finished
// transactions cannot be wounded.
func (st *shardTxn) wound() bool {
	if st.state.CompareAndSwap(stateActive, stateAborted) {
		st.fate.abort()
		return true
	}
	return false
}

// abort transitions an active or prepared transaction to aborted.
func (st *shardTxn) abort() bool {
	for {
		switch cur := st.state.Load(); cur {
		case stateCommitted, stateAborted:
			return false
		default:
			if st.state.CompareAndSwap(cur, stateAborted) {
				st.fate.abort()
				return true
			}
		}
	}
}

// TxnStatus is the queryable participant-side status of a transaction, used
// for in-doubt resolution after coordinator crashes.
type TxnStatus struct {
	State     TxnState
	PrepareTS int64
	CommitTS  int64
}

// Shard is one Paxos group: multi-version storage, a Wound-Wait lock table,
// a prepared-transaction manager, and the safe time t_safe.
type Shard struct {
	id    string
	clock Clock
	log   *StableLog

	mu       sync.Mutex
	safeCond sync.Cond
	store    *mvccStore
	locks    *lockTable
	fates    *fateRegistry
	txns     map[uint64]*shardTxn
	sMax     int64 // max timestamp ever assigned by this shard
	applied  int64 // max commit timestamp applied to the MVCC store
}

// NewShard creates (or restarts) a shard. Durable transaction records are
// replayed from log, so prepared transactions survive a restart with their
// write locks re-acquired and t_safe pinned exactly as before the crash.
func NewShard(id string, clock Clock, log *StableLog) *Shard {
	s := &Shard{
		id:    id,
		clock: clock,
		log:   log,
		store: newMVCCStore(),
		locks: newLockTable(),
		fates: newFateRegistry(),
		txns:  make(map[uint64]*shardTxn),
	}
	s.safeCond.L = &s.mu
	for _, rec := range log.Records() {
		st := &shardTxn{
			id:        rec.TxnID,
			writes:    copyWrites(rec.Writes),
			prepareTS: rec.PrepareTS,
			commitTS:  rec.CommitTS,
			fate:      s.fates.fate(rec.TxnID),
		}
		st.state.Store(int32(rec.State))
		if rec.State == StateAborted {
			st.fate.abort()
		}
		s.txns[rec.TxnID] = st
		switch rec.State {
		case StatePrepared:
			if rec.PrepareTS > s.sMax {
				s.sMax = rec.PrepareTS
			}
			for key := range rec.Writes {
				s.locks.grant(st, key, modeWrite)
			}
		case StateCommitted:
			if rec.CommitTS > s.sMax {
				s.sMax = rec.CommitTS
			}
			for k, v := range rec.Writes {
				s.store.put(k, rec.CommitTS, v)
			}
			if rec.CommitTS > s.applied {
				s.applied = rec.CommitTS
			}
		}
	}
	// t_paxos_safe tracks TT.now().Earliest, so snapshot readers waiting on
	// t_safe must be woken when the clock advances.
	if n, ok := clock.(interface{ OnAdvance(func()) }); ok {
		n.OnAdvance(func() {
			s.mu.Lock()
			s.safeCond.Broadcast()
			s.mu.Unlock()
		})
	}
	return s
}

// ID returns the shard identifier.
func (s *Shard) ID() string { return s.id }

// SMax returns the maximum timestamp ever assigned by this shard.
func (s *Shard) SMax() int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.sMax
}

// SafeTime returns the current t_safe = min(t_paxos_safe, t_tm_safe).
func (s *Shard) SafeTime() int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.safeTimeLocked()
}

// safeTimeLocked computes t_safe:
//
//	t_paxos_safe = max(TT.now().Earliest, max applied commit ts)
//	t_tm_safe    = min(prepare ts of every prepared transaction) - 1
//	t_safe       = min(t_paxos_safe, t_tm_safe)
func (s *Shard) safeTimeLocked() int64 {
	tSafe := s.clock.Now().Earliest
	if s.applied > tSafe {
		tSafe = s.applied
	}
	for _, st := range s.txns {
		if st.state.Load() == statePrepared && st.prepareTS-1 < tSafe {
			tSafe = st.prepareTS - 1
		}
	}
	return tSafe
}

func (s *Shard) ensureTxnLocked(txnID uint64) *shardTxn {
	st, ok := s.txns[txnID]
	if !ok {
		st = newShardTxn(txnID, s.fates.fate(txnID))
		s.txns[txnID] = st
	}
	return st
}

func (s *Shard) beginLocked(txnID uint64) (*shardTxn, error) {
	st := s.ensureTxnLocked(txnID)
	if st.isAborted() {
		return nil, ErrTxnAborted
	}
	return st, nil
}

// setFates adopts a shared fate registry (called when the shard joins a DB)
// and re-points existing transaction records, merging abort state.
func (s *Shard) setFates(r *fateRegistry) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.fates = r
	for id, st := range s.txns {
		f := r.fate(id)
		if st.fate.aborted.Load() {
			f.abort()
		}
		st.fate = f
	}
}

// readForTxn acquires a read lock and returns the newest committed version.
func (s *Shard) readForTxn(txnID uint64, key string) (string, bool, error) {
	s.mu.Lock()
	st, err := s.beginLocked(txnID)
	s.mu.Unlock()
	if err != nil {
		return "", false, err
	}
	if err := s.locks.acquire(st, key, modeRead); err != nil {
		return "", false, err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	v, ok := s.store.get(key, math.MaxInt64)
	return v, ok, nil
}

// writeForTxn acquires a write lock on key for txnID.
func (s *Shard) writeForTxn(txnID uint64, key string) error {
	s.mu.Lock()
	st, err := s.beginLocked(txnID)
	s.mu.Unlock()
	if err != nil {
		return err
	}
	return s.locks.acquire(st, key, modeWrite)
}

// Prepare assigns a prepare timestamp s_prepare > max(s_max, TT.now().Latest),
// durably records the transaction as prepared, and pins t_safe at
// s_prepare - 1 until Commit or Abort. The write locks stay held.
func (s *Shard) Prepare(txnID uint64, writes map[string]string) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st := s.ensureTxnLocked(txnID)
	if st.isAborted() {
		return 0, ErrTxnAborted
	}
	switch st.state.Load() {
	case stateCommitted:
		return 0, ErrTxnCommitted
	case statePrepared:
		if !writesEqual(st.writes, writes) {
			return 0, ErrPrepareConflict
		}
		return st.prepareTS, nil // idempotent prepare replay
	}
	sPrepare := s.sMax + 1
	if latest := s.clock.Now().Latest; latest >= sPrepare {
		sPrepare = latest + 1
	}
	st.writes = copyWrites(writes)
	st.prepareTS = sPrepare
	st.state.Store(statePrepared)
	s.sMax = sPrepare
	s.log.Record(LogRecord{
		TxnID:     txnID,
		State:     StatePrepared,
		PrepareTS: sPrepare,
		Writes:    st.writes,
	})
	s.safeCond.Broadcast()
	return sPrepare, nil
}

// CommitSingle is the single-shard fast path: it assigns
// s_commit = max(s_max + 1, TT.now().Latest), performs Commit Wait while
// still holding the write locks, and only then applies the writes and
// releases the locks.
func (s *Shard) CommitSingle(txnID uint64, writes map[string]string) (int64, error) {
	s.mu.Lock()
	st := s.ensureTxnLocked(txnID)
	if st.isAborted() {
		s.mu.Unlock()
		return 0, ErrTxnAborted
	}
	sCommit := s.sMax + 1
	if latest := s.clock.Now().Latest; latest > sCommit {
		sCommit = latest
	}
	st.writes = copyWrites(writes)
	st.prepareTS = sCommit
	st.state.Store(statePrepared)
	s.sMax = sCommit
	s.log.Record(LogRecord{
		TxnID:     txnID,
		State:     StatePrepared,
		PrepareTS: sCommit,
		Writes:    st.writes,
	})
	s.safeCond.Broadcast()
	s.mu.Unlock()

	// Commit Wait: do not release locks or acknowledge before
	// TT.now().Earliest > s_commit.
	s.clock.WaitUntil(sCommit)

	if err := s.Commit(txnID, sCommit); err != nil {
		return 0, err
	}
	return sCommit, nil
}

// Commit applies a prepared transaction at commitTS and releases its locks.
// It is idempotent: replaying the same (txnID, commitTS) is a no-op, which
// makes coordinator-crash recovery safe.
func (s *Shard) Commit(txnID uint64, commitTS int64) error {
	s.mu.Lock()
	st, ok := s.txns[txnID]
	if !ok {
		s.mu.Unlock()
		return ErrTxnNotFound
	}
	switch st.state.Load() {
	case stateCommitted:
		s.mu.Unlock()
		if st.commitTS == commitTS {
			return nil
		}
		return ErrCommitTSMismatch
	case stateAborted:
		s.mu.Unlock()
		return ErrTxnAborted
	}
	st.state.Store(stateCommitted)
	st.commitTS = commitTS
	if commitTS > s.sMax {
		s.sMax = commitTS
	}
	for k, v := range st.writes {
		s.store.put(k, commitTS, v)
	}
	if commitTS > s.applied {
		s.applied = commitTS
	}
	s.log.Record(LogRecord{
		TxnID:     txnID,
		State:     StateCommitted,
		PrepareTS: st.prepareTS,
		CommitTS:  commitTS,
		Writes:    st.writes,
	})
	s.safeCond.Broadcast()
	s.mu.Unlock()
	s.locks.release(txnID)
	return nil
}

// Abort aborts an active or prepared transaction, releasing its locks and
// un-pinning t_safe. It is idempotent and safe to replay during recovery.
func (s *Shard) Abort(txnID uint64) error {
	s.mu.Lock()
	st, ok := s.txns[txnID]
	if !ok {
		// Record the abort defensively so a late commit replay is rejected.
		st = newShardTxn(txnID, s.fates.fate(txnID))
		st.abort()
		s.txns[txnID] = st
		s.log.Record(LogRecord{TxnID: txnID, State: StateAborted})
		s.mu.Unlock()
		return nil
	}
	switch st.state.Load() {
	case stateCommitted:
		s.mu.Unlock()
		return ErrTxnCommitted
	case stateAborted:
		s.mu.Unlock()
		return nil
	}
	if st.abort() {
		s.log.Record(LogRecord{TxnID: txnID, State: StateAborted})
		s.safeCond.Broadcast()
		s.mu.Unlock()
		s.locks.release(txnID)
		return nil
	}
	// Lost a race with a concurrent commit.
	s.mu.Unlock()
	return ErrTxnCommitted
}

// SnapshotRead returns the committed versions of keys visible at sRead. It
// never takes locks: it blocks only until sRead <= t_safe, guaranteeing the
// snapshot cannot be overwritten by a still-prepared transaction.
func (s *Shard) SnapshotRead(sRead int64, keys []string) map[string]string {
	s.mu.Lock()
	defer s.mu.Unlock()
	for s.safeTimeLocked() < sRead {
		s.safeCond.Wait()
	}
	out := make(map[string]string, len(keys))
	for _, k := range keys {
		if v, ok := s.store.get(k, sRead); ok {
			out[k] = v
		}
	}
	return out
}

// TxnStatus reports the participant-side state of a transaction for in-doubt
// resolution after coordinator or participant failures.
func (s *Shard) TxnStatus(txnID uint64) (TxnStatus, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.txns[txnID]
	if !ok {
		return TxnStatus{}, false
	}
	return TxnStatus{
		State:     TxnState(st.state.Load()),
		PrepareTS: st.prepareTS,
		CommitTS:  st.commitTS,
	}, true
}

// forget drops a purely read-locked transaction record at commit time.
func (s *Shard) forget(txnID uint64) {
	s.mu.Lock()
	delete(s.txns, txnID)
	s.mu.Unlock()
	s.locks.release(txnID)
}

func copyWrites(w map[string]string) map[string]string {
	out := make(map[string]string, len(w))
	for k, v := range w {
		out[k] = v
	}
	return out
}

func writesEqual(a, b map[string]string) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if bv, ok := b[k]; !ok || bv != v {
			return false
		}
	}
	return true
}
