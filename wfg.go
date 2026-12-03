// Package wfg implements a global wait-for graph (WFG) collection, deadlock
// detection and deterministic victim arbitration for distributed transaction
// coordinators.
//
// A per-replica Reporter observes local lock waits and reports them to a
// central Collector as WaitFor(waiterTxn, holderTxn, keyDigest, gen) edges
// carrying a monotonic logical timestamp and the lock-holding generation.
// Before every aggregation the collector evicts residual edges of
// committed/aborted transactions and edges whose lock generation is outdated;
// this suppresses phantom deadlocks produced by stale asynchronous snapshots.
//
// Detector runs Tarjan's strongly-connected-components algorithm and enumerates
// every elementary directed cycle. ResolveVictims computes a deterministic
// minimum vertex hitting set of those cycles: the number of aborted
// transactions is minimized first (so one shared victim breaks every
// overlapping ring), and minimum-cardinality covers are tie-broken by the
// cheapest-sacrifice ranking (fewest modified rows, latest start, no critical
// bottleneck lock, lexicographic transaction id).
//
// The package depends only on the Go standard library, and all Collector
// methods are safe for concurrent use.
package wfg

import "sync/atomic"

// TxnID is the globally unique identifier of a distributed transaction.
type TxnID string

// KeyDigest is an opaque digest of a locked row/key (for example a hash
// prefix); the package never inspects its content.
type KeyDigest string

// NodeID identifies a replica / shard node that reports observations.
type NodeID string

// TxnState is the lifecycle state of a transaction known to the collector.
type TxnState uint8

const (
	// TxnActive is the default state: no terminal outcome has been reported.
	TxnActive TxnState = iota
	// TxnCommitted means the transaction committed; its residual edges are invalid.
	TxnCommitted
	// TxnAborted means the transaction was rolled back / aborted.
	TxnAborted
)

// Terminal reports whether the state is final and its edges must be purged.
func (s TxnState) Terminal() bool {
	return s == TxnCommitted || s == TxnAborted
}

// TxnInfo carries the accounting attributes used by deterministic victim
// ranking. Missing metadata is treated as the zero value (conservative).
type TxnInfo struct {
	ID           TxnID
	StartSeq     uint64 // logical monotonic start timestamp; larger means started later
	ModifiedRows int    // rows modified; smaller is cheaper to abort
	CriticalLock bool   // holds a critical bottleneck lock; penalized
	State        TxnState
	Node         NodeID
}

// Edge is one reported wait-for relationship: Waiter is blocked on the lock
// held by Holder on Key at lock-holding generation Gen.
type Edge struct {
	Waiter TxnID
	Holder TxnID
	Key    KeyDigest
	Gen    uint64 // lock holding generation for Key
	Seq    uint64 // logical monotonic report timestamp
	Node   NodeID // reporting replica
}

// edgeKey is the global deduplication identity of a wait edge.
type edgeKey struct {
	waiter TxnID
	holder TxnID
	key    KeyDigest
}

func (e Edge) edgeKey() edgeKey {
	return edgeKey{waiter: e.Waiter, holder: e.Holder, key: e.Key}
}

// DropStats counts edges removed while aggregating.
type DropStats struct {
	Terminal    int64 // edges touching committed or aborted transactions
	StaleGen    int64 // edges carrying an outdated lock generation
	Released    int64 // edges invalidated by an explicit unlock report
	StaleReport int64 // late reports older than the latest observation
}

// Stats is a consistent size/counters snapshot of the collector.
type Stats struct {
	Edges        int
	Transactions int
	Drops        DropStats
}

// LogicalClock is a monotonic logical clock. Every local event calls Tick;
// receiving a remote timestamp uses Observe (the Lamport receive rule).
type LogicalClock struct {
	seq atomic.Uint64
}

// NewLogicalClock creates a clock starting at zero.
func NewLogicalClock() *LogicalClock {
	return &LogicalClock{}
}

// Tick advances the clock by one and returns the new value.
func (c *LogicalClock) Tick() uint64 {
	return c.seq.Add(1)
}

// Now returns the current clock value without advancing it.
func (c *LogicalClock) Now() uint64 {
	return c.seq.Load()
}

// Observe merges a remote logical timestamp using max(local, remote)+1 and
// returns the new value.
func (c *LogicalClock) Observe(remote uint64) uint64 {
	for {
		current := c.seq.Load()
		next := current + 1
		if remote+1 > next {
			next = remote + 1
		}
		if c.seq.CompareAndSwap(current, next) {
			return next
		}
	}
}
