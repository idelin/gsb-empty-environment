package txengine

import (
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// ColumnFamily identifies one of the three Percolator column families.
type ColumnFamily string

const (
	// CFData contains uncommitted values keyed by (user key, start_ts).
	CFData ColumnFamily = "data"
	// CFLock contains locks keyed by the user key.
	CFLock ColumnFamily = "lock"
	// CFWrite contains commit/rollback records keyed by (user key, timestamp).
	CFWrite ColumnFamily = "write"
)

// OpKind describes whether a transaction writes a value or a tombstone.
type OpKind string

const (
	OpPut    OpKind = "put"
	OpDelete OpKind = "delete"
	// OpRollback is only used in Write records.
	OpRollback OpKind = "rollback"
)

var (
	// ErrLocked is returned when an unexpired lock cannot be resolved yet.
	ErrLocked = errors.New("txengine: key is locked")
	// ErrWriteConflict is returned when a newer committed version exists.
	ErrWriteConflict = errors.New("txengine: write conflict")
	// ErrTxnRolledBack is returned when a transaction has a rollback record.
	ErrTxnRolledBack = errors.New("txengine: transaction was rolled back")
	// ErrAlreadyCommitted is returned when a caller attempts to roll back or
	// modify a committed transaction.
	ErrAlreadyCommitted = errors.New("txengine: transaction already committed")
	// ErrTxnClosed is returned after a transaction has been committed, rolled
	// back, or otherwise closed.
	ErrTxnClosed = errors.New("txengine: transaction is closed")
	// ErrInvalidPrimary is returned when a prewrite names a key that is not in
	// the transaction's write set.
	ErrInvalidPrimary = errors.New("txengine: invalid primary key")
	// ErrLockMissing is returned when a commit cannot find its primary lock and
	// there is no commit record proving that the transaction committed.
	ErrLockMissing = errors.New("txengine: primary lock is missing")
	// ErrDataMissing indicates that a commit record exists but its data version
	// was lost.  This is a storage corruption error rather than a missing key.
	ErrDataMissing = errors.New("txengine: committed data version is missing")
	// ErrNoPrimary indicates that an empty transaction was asked to resolve a
	// lock without a primary key.
	ErrNoPrimary = errors.New("txengine: transaction has no primary key")
)

// LockedError contains the lock that prevented an operation.
type LockedError struct {
	Key  string
	Lock Lock
}

func (e *LockedError) Error() string {
	return fmt.Sprintf("%v: key %q start_ts=%d", ErrLocked, e.Key, e.Lock.StartTS)
}

// Unwrap makes errors.Is(err, ErrLocked) work.
func (e *LockedError) Unwrap() error { return ErrLocked }

// WriteConflictError contains the committed version that conflicted with a
// prewrite.
type WriteConflictError struct {
	Key             string
	StartTS         uint64
	ConflictTS      uint64
	ConflictStartTS uint64
}

func (e *WriteConflictError) Error() string {
	return fmt.Sprintf("%v: key %q start_ts=%d conflicts with commit_ts=%d",
		ErrWriteConflict, e.Key, e.StartTS, e.ConflictTS)
}

// Unwrap makes errors.Is(err, ErrWriteConflict) work.
func (e *WriteConflictError) Unwrap() error { return ErrWriteConflict }

// Lock is the value stored in CFLock.  Primary points at the transaction's
// primary key.  Secondaries is the list required by async commit.  Keys is a
// superset used to make rollback deterministic even when only one lock is
// available after a failure.  TTL is in milliseconds; ExpireAt is a Unix
// nanosecond timestamp and is the authoritative expiry value.
type Lock struct {
	Primary     string   `json:"primary"`
	StartTS     uint64   `json:"start_ts"`
	MinCommitTS uint64   `json:"min_commit_ts"`
	TTL         uint64   `json:"ttl"`
	ExpireAt    int64    `json:"expire_at"`
	AsyncCommit bool     `json:"async_commit"`
	Secondaries []string `json:"secondaries,omitempty"`
	Keys        []string `json:"keys,omitempty"`
	Kind        OpKind   `json:"kind"`
}

// Expired reports whether the lock may be recovered at now.
func (l *Lock) Expired(now time.Time) bool {
	if l == nil {
		return false
	}
	if l.ExpireAt > 0 {
		return !now.Before(time.Unix(0, l.ExpireAt))
	}
	if l.TTL > 0 {
		// Callers that construct locks by hand may only set TTL.  There is no
		// observable creation time in that case, so treat it as expired to make
		// a hand-built stale lock recoverable.  Lock records written by this
		// engine always carry ExpireAt.
		return true
	}
	return false
}

// Clone returns a deep copy of the lock.
func (l Lock) Clone() Lock {
	out := l
	out.Secondaries = append([]string(nil), l.Secondaries...)
	out.Keys = append([]string(nil), l.Keys...)
	return out
}

// WriteRecord is stored in CFWrite.  A rollback record is written at start_ts;
// a committed version is written at commit_ts.  CommitTS is also present in
// the value for easier inspection, while the authoritative version remains the
// suffix of the encoded key.
type WriteRecord struct {
	StartTS  uint64 `json:"start_ts"`
	CommitTS uint64 `json:"commit_ts"`
	Kind     OpKind `json:"kind"`
}

// TxnStatus is the result of resolving a lock.
type TxnStatus uint8

const (
	TxnNotFound TxnStatus = iota
	TxnPending
	TxnCommitted
	TxnRolledBack
)

func (s TxnStatus) String() string {
	switch s {
	case TxnPending:
		return "pending"
	case TxnCommitted:
		return "committed"
	case TxnRolledBack:
		return "rolled_back"
	default:
		return "not_found"
	}
}

// TSO is a central, strictly monotonic timestamp oracle.  Next never returns
// zero, and Observe can be used to advance the oracle past a timestamp that was
// recovered from storage.
type TSO struct {
	mu   sync.Mutex
	last uint64
}

// NewTSO creates a TSO.  An optional initial value is accepted for tests that
// need to model a recovered cluster.
func NewTSO(initial ...uint64) *TSO {
	var start uint64
	if len(initial) > 0 {
		start = initial[0]
	}
	return &TSO{last: start}
}

// Next returns the next timestamp.  Timestamps start at 1.
func (t *TSO) Next() uint64 {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.last++
	if t.last == 0 {
		t.last = 1
	}
	return t.last
}

// Observe advances the oracle to at least ts.  It never moves backwards.
func (t *TSO) Observe(ts uint64) {
	if ts == 0 {
		return
	}
	t.mu.Lock()
	if ts > t.last {
		t.last = ts
	}
	t.mu.Unlock()
}

// Current returns the last allocated or observed timestamp.
func (t *TSO) Current() uint64 {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.last
}

// Clock supplies time for lock expiration.  Tests can use ManualClock.
type Clock interface {
	Now() time.Time
}

type realClock struct{}

func (realClock) Now() time.Time { return time.Now() }

// ManualClock is a concurrency-safe clock controlled by tests.
type ManualClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewManualClock creates a manual clock at now.
func NewManualClock(now time.Time) *ManualClock {
	return &ManualClock{now: now}
}

func (c *ManualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Advance moves the clock forward.
func (c *ManualClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.now = c.now.Add(d)
	c.mu.Unlock()
}

// Set sets the clock.
func (c *ManualClock) Set(now time.Time) {
	c.mu.Lock()
	c.now = now
	c.mu.Unlock()
}

// FaultPoint identifies a protocol boundary at which a test can inject a
// failure.  Injected faults deliberately leave partially written state behind,
// just like a process crash would.
type FaultPoint string

const (
	FaultBeforePrewrite        FaultPoint = "before_prewrite"
	FaultBeforeDataWrite       FaultPoint = "before_data_write"
	FaultAfterDataWrite        FaultPoint = "after_data_write"
	FaultBeforeLockWrite       FaultPoint = "before_lock_write"
	FaultAfterLockWrite        FaultPoint = "after_lock_write"
	FaultBeforePrimaryCommit   FaultPoint = "before_primary_commit"
	FaultAfterPrimaryCommit    FaultPoint = "after_primary_commit"
	FaultBeforeSecondaryCommit FaultPoint = "before_secondary_commit"
	FaultAfterSecondaryCommit  FaultPoint = "after_secondary_commit"
	FaultBeforeLockDelete      FaultPoint = "before_lock_delete"
	FaultBeforeRollback        FaultPoint = "before_rollback"
	FaultBeforeResolve         FaultPoint = "before_resolve"
)

// FaultHook can inject an error at a protocol boundary.  A returned error is
// wrapped as InjectedFault, and mutating operations do not automatically clean
// up state after such a fault.
type FaultHook func(point FaultPoint, key string) error

// InjectedFault is returned when a FaultHook rejects an operation.
type InjectedFault struct {
	Point FaultPoint
	Key   string
	Err   error
}

func (e *InjectedFault) Error() string {
	return fmt.Sprintf("txengine: injected fault at %s for key %q: %v", e.Point, e.Key, e.Err)
}

func (e *InjectedFault) Unwrap() error { return e.Err }

// Option configures an Engine.
type Option func(*Engine)

// WithTTL sets the lock lifetime.  Non-positive values disable automatic lock
// expiration.
func WithTTL(ttl time.Duration) Option {
	return func(e *Engine) { e.ttl = ttl }
}

// WithClock supplies the clock used for lock expiry.
func WithClock(clock Clock) Option {
	return func(e *Engine) {
		if clock != nil {
			e.clock = clock
		}
	}
}

// WithTSO supplies an existing timestamp oracle.
func WithTSO(tso *TSO) Option {
	return func(e *Engine) {
		if tso != nil {
			e.tso = tso
		}
	}
}

// WithAsyncCommit makes transactions use async commit by default.
func WithAsyncCommit(enabled bool) Option {
	return func(e *Engine) { e.asyncCommit = enabled }
}

// WithLockWait configures how long reads/prewrites wait for an unexpired lock
// before returning ErrLocked.  Zero means fail immediately.
func WithLockWait(wait time.Duration) Option {
	return func(e *Engine) {
		if wait < 0 {
			wait = 0
		}
		e.lockWait = wait
	}
}

// WithFaultHook installs a fault-injection hook.
func WithFaultHook(hook FaultHook) Option {
	return func(e *Engine) { e.faultHook = hook }
}

// WithStore replaces the backend store.  It is useful with NewEngine(nil).
func WithStore(store Store) Option {
	return func(e *Engine) {
		if store != nil {
			e.store = store
		}
	}
}

// WithTTL is also available as WithLockTTL to make call sites self-documenting.
func WithLockTTL(ttl time.Duration) Option { return WithTTL(ttl) }

// WithAsyncCommitDefault is an alias for WithAsyncCommit.
func WithAsyncCommitDefault(enabled bool) Option { return WithAsyncCommit(enabled) }

func cloneStrings(in []string) []string {
	out := append([]string(nil), in...)
	sort.Strings(out)
	return out
}

func sortedKeys[V any](m map[string]V) []string {
	keys := make([]string, 0, len(m))
	for key := range m {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}

func encodeJSON(v any) []byte {
	b, _ := json.Marshal(v)
	return b
}

func decodeJSON(b []byte, v any) error {
	return json.Unmarshal(b, v)
}
