package mvcc

import (
	"errors"
	"sync"
	"sync/atomic"

	"prescreen.local/ps-76a561d8b7/hlc"
)

// TxnStatus is the lifecycle state of a transaction attempt.
type TxnStatus int

const (
	txnPending TxnStatus = iota
	txnCommitted
	txnAborted
)

// MaxRestarts bounds the number of transparent restarts a Runner performs.
// Each restart makes forward progress by advancing the read timestamp floor,
// so reaching this limit indicates a livelock rather than ordinary contention.
var MaxRestarts = 10000

// Txn is one transaction attempt. An attempt is single-goroutine; a Runner
// creates fresh attempts transparently when retriable errors occur.
type Txn struct {
	id       TxnID
	cluster  *Cluster
	clock    *hlc.Clock
	priority int

	mu        sync.Mutex
	status    TxnStatus
	readFloor hlc.Timestamp
	readTS    hlc.Timestamp

	// observed is shared across all attempts of one Runner: an observed
	// timestamp captured on a node remains valid after a restart.
	observed map[NodeID]hlc.Timestamp

	writeMu sync.Mutex
	writes  map[NodeID][]string

	readMu   sync.Mutex
	readSnap map[NodeID]map[string]hlc.Timestamp
}

// checkAlive returns TransactionAbortedError when the attempt was aborted by a
// pusher.
func (t *Txn) checkAlive() error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.status == txnAborted {
		return &TransactionAbortedError{TxnID: t.id}
	}
	return nil
}

// captureObserved records the node's HLC time the first time this attempt
// contacts the node. This is the transaction's observation of the node at its
// own start, so versions the node had already issued by then are provably not
// in the transaction's uncertain future. It also merges the remote HLC
// timestamp into the coordinator clock, the message receive rule that lets a
// read-only node track timestamps issued elsewhere without adopting the remote
// clock as the observed bound.
func (t *Txn) captureObserved(shard *Shard) error {
	if _, ok := t.observed[shard.id]; ok {
		return nil
	}
	// Merge the remote node's HLC into the coordinator clock (the HLC receive
	// rule) so read-only coordinators keep tracking timestamps issued
	// elsewhere. After the merge the coordinator's read timestamp is at least
	// the node's current HLC, so the observed bound is recorded as this
	// attempt's read timestamp: any version the node issued at or before it is
	// provably before the transaction, while later versions remain subject to
	// the uncertainty interval.
	if _, err := t.clock.Update(shard.hostClock().Last()); err != nil {
		delete(t.observed, shard.id)
		return err
	}
	t.observed[shard.id] = t.ReadTimestamp()
	return nil
}

// ObservedTimestamp returns the observed timestamp captured on node, if any.
func (t *Txn) ObservedTimestamp(node NodeID) (hlc.Timestamp, bool) {
	ts, ok := t.observed[node]
	return ts, ok
}

// SeedObserved records an observed timestamp for node before any contact. It
// exists for tests that need to construct a specific uncertainty scenario.
func (t *Txn) SeedObserved(node NodeID, ts hlc.Timestamp) {
	t.observed[node] = ts
}

// recordReadSnapshot remembers the read timestamp used for key on node, so
// commit can detect versions published after this transaction's snapshot.
func (t *Txn) recordReadSnapshot(node NodeID, key string, readTS hlc.Timestamp) {
	t.readMu.Lock()
	defer t.readMu.Unlock()
	byNode, ok := t.readSnap[node]
	if !ok {
		byNode = make(map[string]hlc.Timestamp)
		t.readSnap[node] = byNode
	}
	if prev, exists := byNode[key]; !exists || readTS.Before(prev) {
		byNode[key] = readTS
	}
}

// readSnapshotTS returns the earliest recorded read timestamp for key on node.
func (t *Txn) readSnapshotTS(node NodeID, key string) (hlc.Timestamp, bool) {
	t.readMu.Lock()
	defer t.readMu.Unlock()
	byNode, ok := t.readSnap[node]
	if !ok {
		return hlc.Zero, false
	}
	ts, ok := byNode[key]
	return ts, ok
}

// ReadTimestamp returns the timestamp at which this attempt reads.
func (t *Txn) ReadTimestamp() hlc.Timestamp {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.readTS
}

// floor returns the session-wide read timestamp floor under lock.
func (t *Txn) floor() hlc.Timestamp {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.readFloor
}

// pushReadFloor raises the session-wide read timestamp floor above ts.
func (t *Txn) pushReadFloor(ts hlc.Timestamp) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if ts.After(t.readFloor) {
		t.readFloor = ts
	}
}

// ID returns the attempt's identifier.
func (t *Txn) ID() TxnID { return t.id }

// Priority returns the transaction's priority.
func (t *Txn) Priority() int { return t.priority }

// strongerThan implements the deterministic push priority: higher priority
// wins; on ties the lexicographically larger transaction id wins so one side
// always makes progress.
func (t *Txn) strongerThan(other *Txn) bool {
	if t.priority != other.priority {
		return t.priority > other.priority
	}
	return t.id > other.id
}

// addWriteKey records that key on shard carries one of this attempt's intents.
func (t *Txn) addWriteKey(shard *Shard, key string) {
	t.writeMu.Lock()
	defer t.writeMu.Unlock()
	for _, existing := range t.writes[shard.id] {
		if existing == key {
			return
		}
	}
	t.writes[shard.id] = append(t.writes[shard.id], key)
}

// snapshotWrites returns a point-in-time copy of the attempt's write set.
func (t *Txn) snapshotWrites() []shardWrite {
	t.writeMu.Lock()
	defer t.writeMu.Unlock()
	out := make([]shardWrite, 0)
	for nodeID, keys := range t.writes {
		shard := t.cluster.Shard(nodeID)
		for _, key := range keys {
			out = append(out, shardWrite{shard: shard, key: key})
		}
	}
	return out
}

// Get reads key through the cluster at the attempt's read timestamp.
func (t *Txn) Get(key string) ([]byte, error) {
	return t.cluster.Get(t, key)
}

// Put stages a write intent for key through the cluster.
func (t *Txn) Put(key string, value []byte) error {
	return t.cluster.Put(t, key, value)
}

// Runner executes transactional functions, transparently restarting them on
// retriable errors. The read timestamp floor is carried across attempts and
// only moves forward; observed timestamps are per-attempt, since they describe
// the node state at the moment that specific attempt contacts each node.
type Runner struct {
	cluster  *Cluster
	clock    *hlc.Clock
	priority int
	epoch    int64
}

// NewRunner creates an executor whose transactions use clock for their read
// and commit timestamps.
func NewRunner(cluster *Cluster, clock *hlc.Clock, priority int) *Runner {
	return &Runner{
		cluster:  cluster,
		clock:    clock,
		priority: priority,
	}
}

// newAttempt starts one transaction attempt anchored at the current HLC time
// but never below the session read timestamp floor carried by prev (nil for
// the first attempt of a runner).
func (r *Runner) newAttempt(prev *Txn) *Txn {
	atomic.AddInt64(&r.epoch, 1)

	txn := &Txn{
		id:       r.cluster.nextTxnID(r.priority),
		cluster:  r.cluster,
		clock:    r.clock,
		priority: r.priority,
		status:   txnPending,
		observed: make(map[NodeID]hlc.Timestamp),
		writes:   make(map[NodeID][]string),
		readSnap: make(map[NodeID]map[string]hlc.Timestamp),
	}

	startTS := r.clock.Now()
	if prev != nil && prev.floor().After(startTS) {
		startTS = prev.floor().Next()
	}
	txn.readFloor = startTS
	txn.readTS = startTS
	return txn
}

// restartWith builds a replacement attempt after rolling the previous attempt
// back. When conflictTS is set the new read timestamp is advanced strictly
// beyond it, as required by uncertainty and write-too-old restarts.
func (r *Runner) restartWith(prev *Txn, conflictTS hlc.Timestamp) *Txn {
	r.cluster.rollback(prev)
	if conflictTS.After(prev.floor()) {
		prev.pushReadFloor(conflictTS)
	}
	return r.newAttempt(prev)
}

// RunInTxn executes fn inside a transaction and commits when fn succeeds. Any
// retriable error (uncertainty read, pushed/aborted attempt, timestamp-cache
// rejection or intent conflict) transparently restarts fn with an advanced
// read timestamp until it commits or MaxRestarts is exceeded.
func (r *Runner) RunInTxn(fn func(txn *Txn) error) error {
	txn := r.newAttempt(nil)

	for restarts := 0; ; restarts++ {
		err := fn(txn)
		if err == nil {
			commitTS := r.clock.Now()
			if txn.ReadTimestamp().After(commitTS) {
				commitTS = txn.ReadTimestamp().Next()
			}
			if err = r.cluster.commit(txn, commitTS); err == nil {
				txn.mu.Lock()
				txn.status = txnCommitted
				txn.mu.Unlock()
				return nil
			}
		}

		if !IsRetriable(err) || restarts >= MaxRestarts {
			r.cluster.rollback(txn)
			return err
		}

		var conflict hlc.Timestamp
		var uncertainty *ReadWithinUncertaintyIntervalError
		var tooOld *WriteTooOldError
		var writeConflict *WriteConflictError
		switch {
		case errors.As(err, &uncertainty):
			conflict = uncertainty.ConflictTS
		case errors.As(err, &tooOld):
			conflict = tooOld.ExistingTS
		case errors.As(err, &writeConflict):
			conflict = writeConflict.ExistingTS
		}
		txn = r.restartWith(txn, conflict)
	}
}

// Epoch returns the number of attempts started by this runner.
func (r *Runner) Epoch() int { return int(atomic.LoadInt64(&r.epoch)) }
