package wfg

import "sync"

// Collector is the concurrency-safe central aggregation point for global WFG
// edges reported by replica nodes.
type Collector struct {
	mu    sync.RWMutex
	clock *LogicalClock

	edges   map[edgeKey]*Edge
	txns    map[TxnID]*TxnInfo
	lockGen map[KeyDigest]uint64 // highest lock-holding generation observed per key

	drops DropStats
}

// NewCollector creates an empty collector.
func NewCollector() *Collector {
	return &Collector{
		clock:   NewLogicalClock(),
		edges:   make(map[edgeKey]*Edge),
		txns:    make(map[TxnID]*TxnInfo),
		lockGen: make(map[KeyDigest]uint64),
	}
}

// Clock returns the collector's center logical clock, used by the direct
// Collector.WaitFor variant.
func (c *Collector) Clock() *LogicalClock {
	return c.clock
}

// Reporter is a per-replica reporting handle bound to a Collector. It keeps its
// own monotonic logical clock so every node's stream carries ordered
// timestamps.
type Reporter struct {
	collector *Collector
	node      NodeID
	clock     *LogicalClock
}

// Reporter returns a node-scoped reporter for the given replica id.
func (c *Collector) Reporter(node NodeID) *Reporter {
	return &Reporter{collector: c, node: node, clock: NewLogicalClock()}
}

// Clock returns the reporter's monotonic logical clock.
func (r *Reporter) Clock() *LogicalClock {
	return r.clock
}

// WaitFor reports that waiterTxn is blocked on the lock held by holderTxn on
// keyDigest at lock-holding generation gen. The reporter's next monotonic
// logical timestamp is assigned to the edge and returned.
func (r *Reporter) WaitFor(waiterTxn TxnID, holderTxn TxnID, keyDigest KeyDigest, gen uint64) uint64 {
	seq := r.clock.Tick()
	r.collector.ingest(Edge{
		Waiter: waiterTxn,
		Holder: holderTxn,
		Key:    keyDigest,
		Gen:    gen,
		Seq:    seq,
		Node:   r.node,
	})
	return seq
}

// WaitFor is the center-direct variant of Reporter.WaitFor: it assigns a
// timestamp from the collector clock and tags the edge with an empty node.
func (c *Collector) WaitFor(waiterTxn TxnID, holderTxn TxnID, keyDigest KeyDigest, gen uint64) uint64 {
	seq := c.clock.Tick()
	c.ingest(Edge{
		Waiter: waiterTxn,
		Holder: holderTxn,
		Key:    keyDigest,
		Gen:    gen,
		Seq:    seq,
	})
	return seq
}

// RegisterTxn records or updates transaction metadata used by victim ranking.
// Terminal state is sticky: registering metadata for a committed/aborted
// transaction never revives it.
func (c *Collector) RegisterTxn(info TxnInfo) {
	if info.ID == "" {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	if existing, ok := c.txns[info.ID]; ok {
		if existing.State.Terminal() {
			info.State = existing.State
		}
		cp := info
		c.txns[info.ID] = &cp
		return
	}
	if !info.State.Terminal() {
		info.State = TxnActive
	}
	cp := info
	c.txns[info.ID] = &cp
}

// BeginTxn registers an active transaction with its logical start sequence
// and initial modified-row count.
func (c *Collector) BeginTxn(id TxnID, startSeq uint64, modifiedRows int) {
	c.RegisterTxn(TxnInfo{ID: id, StartSeq: startSeq, ModifiedRows: modifiedRows, State: TxnActive})
}

// AddModifiedRows increments the modified-row counter of a transaction.
func (c *Collector) AddModifiedRows(id TxnID, rows int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ensureTxnLocked(id).ModifiedRows += rows
}

// MarkCriticalLock flags or clears a transaction as holding a critical
// bottleneck lock.
func (c *Collector) MarkCriticalLock(id TxnID, critical bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ensureTxnLocked(id).CriticalLock = critical
}

// Commit marks a transaction committed and eagerly purges all of its residual
// wait edges.
func (c *Collector) Commit(id TxnID) {
	c.terminal(id, TxnCommitted)
}

// Abort marks a transaction aborted/rolled back and eagerly purges all of its
// residual wait edges.
func (c *Collector) Abort(id TxnID) {
	c.terminal(id, TxnAborted)
}

// Release reports that holder released its lock on key at generation gen. Every
// wait edge blocked on that exact lock incarnation is removed; this is the
// lock-side counterpart of a WaitFor report.
func (c *Collector) Release(holder TxnID, key KeyDigest, gen uint64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	for k, e := range c.edges {
		if e.Holder == holder && e.Key == key && e.Gen == gen {
			delete(c.edges, k)
			c.drops.Released++
		}
	}
}

// Acquire records a lock-holding generation even when no waiter is currently
// reporting. Newer generations make older edge snapshots stale and therefore
// suppress phantom deadlocks.
func (c *Collector) Acquire(holder TxnID, key KeyDigest, gen uint64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ensureTxnLocked(holder)
	if gen > c.lockGen[key] {
		c.lockGen[key] = gen
	}
}

// Stats returns a consistent snapshot of collector size and eviction counters.
func (c *Collector) Stats() Stats {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return Stats{Edges: len(c.edges), Transactions: len(c.txns), Drops: c.drops}
}

// Compact runs aggregation-time eviction and returns the updated counters.
// Snapshot and Detect invoke it automatically.
func (c *Collector) Compact() DropStats {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.compactLocked()
	return c.drops
}

// Snapshot returns a compacted point-in-time copy of the aggregated graph.
// Compaction purges residual edges of terminal transactions and edges carrying
// an outdated lock generation before the copy is built, so detection never
// observes ghost edges.
func (c *Collector) Snapshot() Snapshot {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.compactLocked()

	snap := Snapshot{
		Edges: make([]Edge, 0, len(c.edges)),
		Txns:  make(map[TxnID]TxnInfo, len(c.txns)),
		Drop:  c.drops,
	}
	for _, e := range c.edges {
		snap.Edges = append(snap.Edges, *e)
	}
	for id, info := range c.txns {
		snap.Txns[id] = *info
	}
	return snap
}

func (c *Collector) terminal(id TxnID, state TxnState) {
	c.mu.Lock()
	defer c.mu.Unlock()
	info := c.ensureTxnLocked(id)
	info.State = state
	for k, e := range c.edges {
		if e.Waiter == id || e.Holder == id {
			delete(c.edges, k)
			c.drops.Terminal++
		}
	}
}

// ensureTxnLocked returns the metadata record for id, creating an active stub
// when a report references a transaction that never registered metadata.
// The caller must hold c.mu.
func (c *Collector) ensureTxnLocked(id TxnID) *TxnInfo {
	info, ok := c.txns[id]
	if !ok {
		info = &TxnInfo{ID: id, State: TxnActive}
		c.txns[id] = info
	}
	return info
}

// ingest validates and stores one reported edge. The lock is held for the whole
// check-and-update sequence so concurrent unlocks and snapshots are linearizable.
func (c *Collector) ingest(e Edge) {
	c.mu.Lock()
	defer c.mu.Unlock()

	waiter := c.ensureTxnLocked(e.Waiter)
	holder := c.ensureTxnLocked(e.Holder)
	if waiter.State.Terminal() || holder.State.Terminal() {
		c.drops.Terminal++
		return
	}

	if e.Gen < c.lockGen[e.Key] {
		c.drops.StaleGen++
		return
	}
	if e.Gen > c.lockGen[e.Key] {
		c.lockGen[e.Key] = e.Gen
	}

	k := e.edgeKey()
	if old, ok := c.edges[k]; ok {
		// Within one replica stream an older timestamp is a late duplicate.
		if e.Node != "" && e.Node == old.Node && e.Seq < old.Seq {
			c.drops.StaleReport++
			return
		}
		*old = e
		return
	}
	edge := e
	c.edges[k] = &edge
}

// compactLocked applies the aggregation eviction rules to the live edge set.
// The caller must hold c.mu (write lock).
func (c *Collector) compactLocked() {
	for k, e := range c.edges {
		if info, ok := c.txns[e.Waiter]; ok && info.State.Terminal() {
			delete(c.edges, k)
			c.drops.Terminal++
			continue
		}
		if info, ok := c.txns[e.Holder]; ok && info.State.Terminal() {
			delete(c.edges, k)
			c.drops.Terminal++
			continue
		}
		if current := c.lockGen[e.Key]; e.Gen < current {
			delete(c.edges, k)
			c.drops.StaleGen++
		}
	}
}

// Snapshot is a point-in-time, detached view used by the detector.
type Snapshot struct {
	Edges []Edge
	Txns  map[TxnID]TxnInfo
	Drop  DropStats
}
