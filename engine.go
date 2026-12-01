package txengine

import (
	"errors"
	"sync"
	"time"
)

// ErrNotFound is returned by GetValue when a key has no visible value.
var ErrNotFound = errors.New("txengine: key not found")

// Engine coordinates timestamp allocation, transaction state, lock
// resolution, and the three column families.
//
// All mutating protocol decisions are serialized by Engine.mu.  This keeps a
// TTL-expiry rollback and a delayed client commit mutually exclusive: whichever
// decision obtains the mutex first is durably recorded, and the losing path
// observes the winner's record.
type Engine struct {
	mu sync.Mutex

	store       Store
	tso         *TSO
	clock       Clock
	ttl         time.Duration
	asyncCommit bool
	lockWait    time.Duration
	faultHook   FaultHook
}

// NewEngine creates an engine.  If store is nil, a four-shard MemoryStore is
// created automatically.  The default lock TTL is three seconds and async
// commit is off; use options to change either.
func NewEngine(store Store, opts ...Option) *Engine {
	if store == nil {
		store = NewMemoryStore(4)
	}
	e := &Engine{
		store: store,
		tso:   NewTSO(),
		clock: realClock{},
		ttl:   3 * time.Second,
	}
	for _, opt := range opts {
		if opt != nil {
			opt(e)
		}
	}
	if e.store == nil {
		e.store = NewMemoryStore(4)
	}
	if e.tso == nil {
		e.tso = NewTSO()
	}
	if e.clock == nil {
		e.clock = realClock{}
	}
	if recovered, err := recoverMaxTimestamp(e.store); err == nil {
		e.tso.Observe(recovered)
	}
	return e
}

// New is an alias for NewEngine.
func New(store Store, opts ...Option) *Engine { return NewEngine(store, opts...) }

// NewMemoryEngine creates an engine backed by an in-memory sharded store.
func NewMemoryEngine(shardCount int, opts ...Option) *Engine {
	return NewEngine(NewMemoryStore(shardCount), opts...)
}

// Store returns the backend store.
func (e *Engine) Store() Store { return e.store }

// TSO returns the engine's timestamp oracle.
func (e *Engine) TSO() *TSO { return e.tso }

// Begin starts a snapshot transaction.  The transaction's read timestamp is
// allocated immediately.  Async commit defaults to the engine setting.
func (e *Engine) Begin() (*Txn, error) {
	return &Txn{
		engine:    e,
		startTS:   e.tso.Next(),
		writes:    make(map[string]pendingWrite),
		minCommit: make(map[string]uint64),
		async:     e.asyncCommit,
	}, nil
}

// BeginTxn is a convenience form of Begin for callers that do not need the
// (currently always nil) error.
func (e *Engine) BeginTxn() *Txn {
	txn, _ := e.Begin()
	return txn
}

// BeginTx is an alias for Begin.
func (e *Engine) BeginTx() (*Txn, error) { return e.Begin() }

// BeginAsync starts a transaction with async commit enabled.
func (e *Engine) BeginAsync() (*Txn, error) {
	txn, err := e.Begin()
	if err == nil {
		txn.SetAsyncCommit(true)
	}
	return txn, err
}

// Get returns the value visible at a fresh snapshot.  Unresolved locks are
// resolved if possible; if a live lock cannot be resolved and no lock wait is
// configured, ErrLocked is returned.
func (e *Engine) Get(key string) ([]byte, bool, error) {
	txn, err := e.Begin()
	if err != nil {
		return nil, false, err
	}
	return txn.Get(key)
}

// GetValue is like Get but maps a missing key to ErrNotFound.
func (e *Engine) GetValue(key string) ([]byte, error) {
	value, ok, err := e.Get(key)
	if err != nil {
		return nil, err
	}
	if !ok {
		return nil, ErrNotFound
	}
	return value, nil
}

// Put atomically commits a single-key put at a new timestamp.
func (e *Engine) Put(key string, value []byte) error {
	txn, err := e.Begin()
	if err != nil {
		return err
	}
	if err := txn.Set(key, value); err != nil {
		return err
	}
	return txn.Commit()
}

// Set is an alias for Put.
func (e *Engine) Set(key string, value []byte) error { return e.Put(key, value) }

// Delete atomically commits a single-key deletion.
func (e *Engine) Delete(key string) error {
	txn, err := e.Begin()
	if err != nil {
		return err
	}
	if err := txn.Delete(key); err != nil {
		return err
	}
	return txn.Commit()
}

// ResolveLock attempts to resolve the lock currently held for key.
//
// The returned status is TxnNotFound when no lock exists, TxnPending when a
// live transaction cannot yet be resolved, TxnCommitted with the effective
// commit timestamp, or TxnRolledBack.
func (e *Engine) ResolveLock(key string) (TxnStatus, uint64, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.resolveKeyLocked(key)
}

// Resolve is a convenience wrapper around ResolveLock.
func (e *Engine) Resolve(key string) error {
	status, _, err := e.ResolveLock(key)
	if err != nil {
		return err
	}
	if status == TxnPending {
		return &LockedError{Key: key}
	}
	return nil
}

// ResolveAllLocks scans the Lock column family and resolves every lock it can.
// It returns the number of lock records that were committed or rolled back.
// Live, unexpired locks remain pending and are not counted as resolved.
func (e *Engine) ResolveAllLocks() (int, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	locks, err := e.store.Scan(CFLock, nil, nil)
	if err != nil {
		return 0, err
	}
	resolved := 0
	for _, kv := range locks {
		key := string(kv.Key)
		status, _, err := e.resolveKeyLocked(key)
		if err != nil {
			return resolved, err
		}
		if status == TxnCommitted || status == TxnRolledBack {
			resolved++
		}
	}
	return resolved, nil
}

// Recover is an alias for ResolveAllLocks.
func (e *Engine) Recover() (int, error) { return e.ResolveAllLocks() }

func (e *Engine) now() time.Time { return e.clock.Now() }

func (e *Engine) fault(point FaultPoint, key string) error {
	if e.faultHook == nil {
		return nil
	}
	if err := e.faultHook(point, key); err != nil {
		return &InjectedFault{Point: point, Key: key, Err: err}
	}
	return nil
}

func (e *Engine) expiryDeadline() int64 {
	if e.ttl <= 0 {
		return 0
	}
	return e.now().Add(e.ttl).UnixNano()
}

func (e *Engine) ttlMillis() uint64 {
	if e.ttl <= 0 {
		return 0
	}
	ms := e.ttl.Milliseconds()
	if ms < 1 {
		ms = 1
	}
	return uint64(ms)
}

// recoverMaxTimestamp scans persisted versions and locks so a restarted engine
// never issues a start_ts below data that is already in the store.  A shared
// TSO can still be supplied with WithTSO when several engines are active.
func recoverMaxTimestamp(store Store) (uint64, error) {
	var maxTS uint64
	for _, cf := range []ColumnFamily{CFData, CFWrite} {
		pairs, err := store.Scan(cf, nil, nil)
		if err != nil {
			return 0, err
		}
		for _, pair := range pairs {
			_, version, err := decodeVersionedKey(pair.Key)
			if err == nil && version > maxTS {
				maxTS = version
			}
		}
	}
	locks, err := store.Scan(CFLock, nil, nil)
	if err != nil {
		return 0, err
	}
	for _, pair := range locks {
		lock, err := DecodeLock(pair.Value)
		if err != nil {
			continue
		}
		maxTS = MaxUint64(maxTS, lock.StartTS)
		maxTS = MaxUint64(maxTS, lock.MinCommitTS)
	}
	return maxTS, nil
}

// MaxUint64 returns the larger value.
func MaxUint64(a, b uint64) uint64 {
	if a > b {
		return a
	}
	return b
}

// MinUint64 returns the smaller value.
func MinUint64(a, b uint64) uint64 {
	if a < b {
		return a
	}
	return b
}
