package deltamain

import (
	"errors"
	"sync"
	"sync/atomic"
)

// Sentinel errors reported by the transaction layer.
var (
	// ErrConflict is returned by Commit when a concurrent transaction
	// modified a key after this transaction started (first-committer-wins).
	ErrConflict = errors.New("deltamain: write-write conflict, transaction aborted")
	// ErrClosed is reported after the database has been shut down.
	ErrClosed = errors.New("deltamain: database closed")
	// ErrMergeInProgress is reported when a merge is requested while the
	// previous generation has not cut over yet.
	ErrMergeInProgress = errors.New("deltamain: delta merge already in progress")
)

// DB is a partition-scoped hybrid store coordinating the Main column
// segment with the two row-oriented delta layers.
//
// Lock discipline:
//
//	commitMu serializes transaction commits and is also held briefly by
//	merge freeze/cutover so no commit can straddle a topology switch.
//	db.mu protects the global view pointer, layer id generation and the
//	garbage list. The heavy part of a merge holds neither lock, which is
//	why Delta2 writes are never blocked while Main+Delta1 are compacted.
type DB struct {
	commitMu sync.Mutex

	mu      sync.Mutex
	view    *View
	retired []*View
	nextID  int64
	closed  bool

	clock           atomic.Int64
	openSnapshots   atomic.Int64
	mergesCompleted atomic.Int64
	mergesRunning   atomic.Int64

	mergeMu sync.Mutex

	stopOnce sync.Once
	stopCh   chan struct{}
	wg       sync.WaitGroup
}

// New creates an empty database whose active layer is a fresh Delta2.
func New() *DB {
	db := &DB{stopCh: make(chan struct{})}
	db.nextID = 1
	delta2 := NewDeltaLayer(db.allocIDLocked())
	db.view = newView(db.allocIDLocked(), nil, nil, delta2)
	return db
}

func (db *DB) allocIDLocked() int64 {
	id := db.nextID
	db.nextID++
	return id
}

// CurrentView returns the currently published topology.
func (db *DB) CurrentView() *View {
	db.mu.Lock()
	v := db.view
	db.mu.Unlock()
	return v
}

// Snapshot opens a read handle pinned to the current view. The handle
// must be Closed once the reader is done.
func (db *DB) Snapshot() *Snapshot {
	db.commitMu.Lock()
	db.mu.Lock()
	v := db.view
	db.acquireView(v)
	readTS := db.clock.Load()
	db.mu.Unlock()
	db.commitMu.Unlock()

	db.openSnapshots.Add(1)
	return &Snapshot{db: db, view: v, readTS: readTS}
}

// Begin starts a read-write transaction under snapshot isolation.
//
// The transaction captures the current view and read watermark; its own
// mutations buffer locally and stay invisible to other transactions
// until Commit. Rollback discards them without touching any layer.
func (db *DB) Begin() *Txn {
	db.commitMu.Lock()
	db.mu.Lock()
	v := db.view
	db.acquireView(v)
	readTS := db.clock.Load()
	db.mu.Unlock()
	db.commitMu.Unlock()

	return &Txn{
		db:      db,
		view:    v,
		readTS:  readTS,
		pending: make(map[string]txnMutation),
	}
}

// Close stops background mergers and rejects further use. Outstanding
// snapshots remain usable until individually closed.
func (db *DB) Close() error {
	db.stopOnce.Do(func() {
		close(db.stopCh)
		db.wg.Wait()
		db.mu.Lock()
		db.closed = true
		db.mu.Unlock()
	})
	return nil
}

// Stats is a point-in-time operational snapshot of the store.
type Stats struct {
	ViewID          int64
	MainRows        int
	MainLiveRows    int
	DictionarySize  int
	Delta1Rows      int
	Delta1LiveRows  int
	Delta2Rows      int
	Delta2LiveRows  int
	LogicalClock    int64
	OpenSnapshots   int64
	MergesCompleted int64
	MergesRunning   int64
	RetiredViews    int
}

// Stats returns counters describing the current generation.
func (db *DB) Stats() Stats {
	db.mu.Lock()
	v := db.view
	retired := len(db.retired)
	db.mu.Unlock()

	st := Stats{
		ViewID:          v.id,
		Delta2Rows:      v.delta2.Rows(),
		Delta2LiveRows:  v.delta2.LiveRows(),
		LogicalClock:    db.clock.Load(),
		OpenSnapshots:   db.openSnapshots.Load(),
		MergesCompleted: db.mergesCompleted.Load(),
		MergesRunning:   db.mergesRunning.Load(),
		RetiredViews:    retired,
	}
	if v.delta1 != nil {
		st.Delta1Rows = v.delta1.Rows()
		st.Delta1LiveRows = v.delta1.LiveRows()
	}
	if v.main != nil {
		st.MainRows = v.main.Rows()
		st.MainLiveRows = v.main.LiveRows()
		st.DictionarySize = v.main.DictionarySize()
	}
	return st
}

// tick returns the next monotonic logical timestamp.
func (db *DB) tickLocked() int64 {
	ts := db.clock.Add(1)
	return ts
}
