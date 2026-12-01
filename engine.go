// Package mvkv implements a zero-dependency, in-memory, multi-version
// key-value engine with etcd-style semantics:
//
//   - a single global, monotonically increasing revision,
//   - multi-version key records (createRevision, modRevision, version, lease),
//   - atomic If/Then/Else compare-and-swap transactions,
//   - TTL based leases whose expiry atomically deletes every attached key,
//   - watch streams with prefix filtering and arbitrary historical start
//     revisions (replay followed by a seamless live handoff),
//   - history compaction with explicit ErrCompacted rejection.
//
// All engine state is protected by one RWMutex; lease expiry is driven by a
// single background goroutine, which makes lease renewal and lease eviction
// strictly mutually exclusive.
package mvkv

import (
	"errors"
	"sort"
	"sync"
	"time"
)

// EventType identifies the kind of mutation represented by an Event.
type EventType int

const (
	// EventPut is emitted on key creation or modification.
	EventPut EventType = iota
	// EventDelete is emitted on key deletion, including lease driven eviction.
	EventDelete
)

func (t EventType) String() string {
	switch t {
	case EventPut:
		return "PUT"
	case EventDelete:
		return "DELETE"
	default:
		return "UNKNOWN"
	}
}

// KeyValue is one versioned record of a key.
type KeyValue struct {
	// Key is the full key.
	Key []byte
	// Value is the value currently associated with the key.
	Value []byte
	// CreateRevision is the revision at which the key was first created.
	CreateRevision int64
	// ModRevision is the revision of the most recent modification. For the
	// key carried by a DELETE event it equals the deletion revision.
	ModRevision int64
	// Version counts modifications since creation (1 on first put).
	Version int64
	// Lease is the ID of the lease bound to the key, or 0 when unbound.
	Lease int64
}

// clone returns a deep copy of the KeyValue so engine-internal slices never
// alias caller owned memory.
func (kv *KeyValue) clone() *KeyValue {
	if kv == nil {
		return nil
	}
	out := &KeyValue{
		CreateRevision: kv.CreateRevision,
		ModRevision:    kv.ModRevision,
		Version:        kv.Version,
		Lease:          kv.Lease,
	}
	if kv.Key != nil {
		out.Key = append([]byte(nil), kv.Key...)
	}
	if kv.Value != nil {
		out.Value = append([]byte(nil), kv.Value...)
	}
	return out
}

// Event is a single key change belonging to exactly one revision.
type Event struct {
	// Type is EventPut or EventDelete.
	Type EventType
	// Kv is the resulting key state. For a DELETE event it carries the
	// previous key value with ModRevision set to the deletion revision.
	Kv *KeyValue
	// PrevKv is the key state before the mutation, nil if the key did not
	// exist (a put that creates a new key).
	PrevKv *KeyValue
}

// Lease describes a TTL based lease.
type Lease struct {
	// ID is the unique, positive lease identifier.
	ID int64
	// TTL is the granted time-to-live in seconds.
	TTL int64
	// GrantedAt is the grant time.
	GrantedAt time.Time
	// Expiry is the current absolute deadline, extended by KeepAlive.
	Expiry time.Time
}

// Engine is the multi-version key-value engine. A zero Engine is not usable;
// create one with New.
type Engine struct {
	mu sync.RWMutex

	// rev is the global current revision.
	rev int64
	// compactRev is the highest revision whose history has been compacted.
	compactRev int64
	// history[rev] holds the events of that revision. Index 0 is unused.
	history [][]*Event

	// kv stores the live key state keyed by the string form of the key.
	kv map[string]*KeyValue

	// leases stores live leases keyed by lease ID.
	leases map[int64]*Lease
	// leaseKeys maps a lease ID to the set of keys currently attached to it.
	leaseKeys map[int64]map[string]struct{}
	nextLease int64

	// watchers are all registered, non-finished watchers.
	watchers  map[int64]*watcher
	nextWatch int64

	// wake signals the expiry goroutine that a deadline may have changed.
	wake chan struct{}
	// stopC is closed by Close to terminate the expiry goroutine.
	stopC    chan struct{}
	stopOnce sync.Once
	closed   bool
}

// New creates an Engine and starts its background lease expiry goroutine.
// Call Close to release the goroutine.
func New() *Engine {
	e := &Engine{
		history:   make([][]*Event, 1),
		kv:        make(map[string]*KeyValue),
		leases:    make(map[int64]*Lease),
		leaseKeys: make(map[int64]map[string]struct{}),
		watchers:  make(map[int64]*watcher),
		wake:      make(chan struct{}, 1),
		stopC:     make(chan struct{}),
	}
	go e.expiryLoop()
	return e
}

// Close stops the background expiry goroutine. Watchers created on the engine
// are not force-closed; cancel their contexts instead.
func (e *Engine) Close() {
	e.stopOnce.Do(func() {
		e.mu.Lock()
		e.closed = true
		e.mu.Unlock()
		close(e.stopC)
	})
}

// Revision returns the current global revision.
func (e *Engine) Revision() int64 {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.rev
}

// CompactRevision returns the highest revision whose history was compacted.
func (e *Engine) CompactRevision() int64 {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.compactRev
}

// signal wakes the expiry goroutine. It is non-blocking and safe to call with
// the engine lock held.
func (e *Engine) signal() {
	select {
	case e.wake <- struct{}{}:
	default:
	}
}

// advance returns the revision under which the next mutation must be recorded,
// growing the history slice as needed. Callers must hold e.mu in write mode.
func (e *Engine) advance() int64 {
	e.rev++
	if int64(len(e.history)) <= e.rev {
		e.history = append(e.history, make([][]*Event, e.rev-int64(len(e.history))+1)...)
	}
	return e.rev
}

// dispatch fans a revision's events out to every matching watcher. Callers
// must hold e.mu. Watcher queues are bounded and per-watcher, so enqueue never
// blocks engine mutation.
func (e *Engine) dispatch(rev int64, events []*Event) {
	if len(e.watchers) == 0 {
		return
	}
	ids := make([]int64, 0, len(e.watchers))
	for id := range e.watchers {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		w := e.watchers[id]
		matched := make([]*Event, 0, len(events))
		for _, ev := range events {
			if w.match(ev.Kv.Key) {
				matched = append(matched, ev)
			}
		}
		if len(matched) > 0 {
			w.enqueue(rev, matched)
		}
	}
}

var (
	// ErrCompacted indicates that the requested revision is older than the
	// current compaction watermark and its history is no longer available.
	ErrCompacted = errors.New("mvkv: requested revision has been compacted")
	// ErrFutureRev indicates that the requested revision is greater than the
	// current revision.
	ErrFutureRev = errors.New("mvkv: requested revision is in the future")
	// ErrLeaseNotFound indicates an operation on an unknown or expired lease.
	ErrLeaseNotFound = errors.New("mvkv: lease not found")
	// ErrEngineClosed indicates the engine has been closed.
	ErrEngineClosed = errors.New("mvkv: engine is closed")
)

// CompactionError wraps ErrCompacted and reports the current compaction
// watermark so callers know from which revision history remains available.
type CompactionError struct {
	// CompactRevision is the highest revision that has been compacted.
	CompactRevision int64
	// RequestedRevision is the revision the caller asked for.
	RequestedRevision int64
}

func (c *CompactionError) Error() string {
	return ErrCompacted.Error()
}

// Unwrap exposes the sentinel for errors.Is(err, ErrCompacted).
func (c *CompactionError) Unwrap() error {
	return ErrCompacted
}

// compacted builds the typed compaction error for a requested revision.
func (e *Engine) compacted(requested int64) error {
	return &CompactionError{CompactRevision: e.compactRev, RequestedRevision: requested}
}
