package reorderbuffer

import (
	"container/heap"
	"fmt"
	"sort"
)

// Buffer is a PostgreSQL-style logical decoding reorder buffer.
//
// A Buffer is not safe for concurrent use.  Input events must be offered in
// WAL order (non-decreasing record LSN); the buffer reorders changes by
// transaction and emits committed transactions by commit LSN.
type Buffer struct {
	workMem   int64
	store     SpillStore
	ownsStore bool

	txns map[XID]*transaction

	memHeap   txnMemHeap
	firstHeap firstHeap

	activeMem     int64
	peakActiveMem int64
	spilledBytes  int64
	spillBlocks   int

	seq      uint64
	readySeq uint64
	ready    committedHeap
	outputs  map[*Committed]struct{}
	retained []retainedOutput

	confirmedFlush LSN
	restartLSN     LSN
	lastSeenLSN    LSN
	closed         bool
}

// ReorderBuffer is an alias for Buffer, matching PostgreSQL's terminology.
type ReorderBuffer = Buffer

type retainedOutput struct {
	firstLSN  LSN
	commitLSN LSN
}

// New creates a reorder buffer.  When Config.Store is nil a private
// FileSpillStore is created under os.TempDir(); if WorkMem is zero (unlimited)
// an in-memory store is used instead because no spill can occur.
func New(cfg Config) (*Buffer, error) {
	if cfg.WorkMem < 0 {
		return nil, fmt.Errorf("%w: WorkMem must be >= 0", ErrInvalidConfig)
	}
	if cfg.ConfirmedFlushLSN != 0 && cfg.ConfirmedFlushLSN < cfg.StartLSN {
		return nil, fmt.Errorf("%w: ConfirmedFlushLSN %s is before StartLSN %s",
			ErrInvalidConfig, cfg.ConfirmedFlushLSN, cfg.StartLSN)
	}

	store := cfg.Store
	ownsStore := false
	if store == nil {
		if cfg.WorkMem > 0 {
			fs, err := NewFileSpillStore("")
			if err != nil {
				return nil, err
			}
			store = fs
		} else {
			store = NewMemorySpillStore()
		}
		ownsStore = true
	}

	b := &Buffer{
		workMem:        cfg.WorkMem,
		store:          store,
		ownsStore:      ownsStore,
		txns:           make(map[XID]*transaction),
		outputs:        make(map[*Committed]struct{}),
		confirmedFlush: cfg.ConfirmedFlushLSN,
		restartLSN:     cfg.StartLSN,
	}
	b.refreshRestart()
	return b, nil
}

// NewReorderBuffer is an alias for New.
func NewReorderBuffer(cfg Config) (*Buffer, error) { return New(cfg) }

// WorkMem returns the configured hard in-memory change budget.
func (b *Buffer) WorkMem() int64 { return b.workMem }

// RestartLSN returns the slot restart position.  It is the oldest first-change
// LSN among active transactions and not-yet-consumed committed outputs, so it
// never moves past a long transaction's first change.  When nothing is pending
// it advances to max(lastSeenLSN, ConfirmedFlushLSN).  The value is monotonic.
func (b *Buffer) RestartLSN() LSN { return b.restartLSN }

// ConfirmedFlushLSN returns the downstream acknowledgement watermark.
func (b *Buffer) ConfirmedFlushLSN() LSN { return b.confirmedFlush }

// OldestActiveLSN returns the first-change LSN of the oldest active
// transaction.  Transactions that have produced no changes do not constrain
// decoding.
func (b *Buffer) OldestActiveLSN() (LSN, bool) {
	if b.firstHeap.Len() == 0 {
		return 0, false
	}
	return b.firstHeap[0].firstLSN, true
}

// Stats returns current memory and spill accounting.
func (b *Buffer) Stats() Stats {
	return Stats{
		ActiveTxns:         len(b.txns),
		ActiveMemBytes:     b.activeMem,
		PeakActiveMemBytes: b.peakActiveMem,
		SpilledBytes:       b.spilledBytes,
		SpillBlocks:        b.spillBlocks,
		ReadyTxns:          len(b.ready),
		OpenOutputs:        len(b.outputs),
		RestartLSN:         b.restartLSN,
		ConfirmedFlushLSN:  b.confirmedFlush,
	}
}

func (b *Buffer) ensureOpen() error {
	if b.closed {
		return ErrClosed
	}
	return nil
}

func (b *Buffer) getOrCreate(xid XID) (t *transaction, created bool) {
	if t = b.txns[xid]; t != nil {
		return t, false
	}
	t = newTransaction(xid)
	b.txns[xid] = t
	b.memHeapPush(t)
	return t, true
}

// Change ingests one physical WAL change.  Changes for the same XID may
// interleave arbitrarily with other transactions.  The payload is copied.
func (b *Buffer) Change(ch Change) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	if err := ch.validate(); err != nil {
		return err
	}
	ch = ch.clone()
	size := ch.Size()

	t, created := b.getOrCreate(ch.XID)
	b.seq++
	rec := record{seq: b.seq, change: ch}

	if b.workMem > 0 && size > b.workMem {
		seg, err := writeSpillBlock(b.store, []record{rec})
		if err != nil {
			if created && len(t.records) == 0 && len(t.spillSegs) == 0 {
				b.detachActive(t)
			}
			return err
		}
		t.spillSegs = append(t.spillSegs, seg)
		b.spilledBytes += seg.bytes
		b.spillBlocks++
		b.noteLSN(ch.LSN)
		b.updateFirst(t, rec)
		b.refreshRestart()
		return nil
	}

	if err := b.evictFor(size); err != nil {
		if created && len(t.records) == 0 && len(t.spillSegs) == 0 {
			b.detachActive(t)
		}
		return err
	}

	t.records = append(t.records, rec)
	t.memBytes += size
	b.activeMem += size
	if b.activeMem > b.peakActiveMem {
		b.peakActiveMem = b.activeMem
	}
	b.memHeapFix(t)
	b.noteLSN(ch.LSN)
	b.updateFirst(t, rec)
	b.refreshRestart()
	return nil
}

func (b *Buffer) updateFirst(t *transaction, rec record) {
	if !t.hasFirst || rec.change.LSN < t.firstLSN {
		t.hasFirst = true
		t.firstLSN = rec.change.LSN
		t.firstSeq = rec.seq
		if t.firstIndex >= 0 {
			b.firstHeapFix(t)
		} else {
			heapPushFirst(&b.firstHeap, t)
		}
	}
}

func (b *Buffer) noteLSN(lsn LSN) {
	if lsn > b.lastSeenLSN {
		b.lastSeenLSN = lsn
	}
}

// evictFor makes room for extra bytes by spilling the currently largest
// in-memory transactions.  It is called before appending, which keeps the
// active-memory peak at or below WorkMem.
func (b *Buffer) evictFor(extra int64) error {
	if b.workMem <= 0 {
		return nil
	}
	for b.activeMem+extra > b.workMem && b.memHeap.Len() > 0 {
		t := b.memHeap[0]
		if t.memBytes == 0 {
			break
		}
		if err := b.spillTxn(t); err != nil {
			return err
		}
	}
	return nil
}

func (b *Buffer) spillTxn(t *transaction) error {
	if len(t.records) == 0 {
		return nil
	}
	sort.Slice(t.records, func(i, j int) bool {
		if t.records[i].change.LSN != t.records[j].change.LSN {
			return t.records[i].change.LSN < t.records[j].change.LSN
		}
		return t.records[i].seq < t.records[j].seq
	})
	seg, err := writeSpillBlock(b.store, t.records)
	if err != nil {
		return err
	}
	t.spillSegs = append(t.spillSegs, seg)
	b.spilledBytes += seg.bytes
	b.spillBlocks++

	b.activeMem -= t.memBytes
	if b.activeMem < 0 {
		b.activeMem = 0
	}
	t.memBytes = 0
	t.records = nil
	b.memHeapFix(t)
	return nil
}

// Assign records XLOG_XACT_ASSIGNMENT.  The subtransaction may already have
// changes and children, in which case its whole subtree is moved under the new
// parent.  Assign is idempotent for an existing parent link.
func (b *Buffer) Assign(parentXID, subXID XID) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	if parentXID == subXID {
		return fmt.Errorf("%w: xid %s assigned to itself", ErrCycle, subXID)
	}

	parent, parentCreated := b.getOrCreate(parentXID)
	sub, subCreated := b.getOrCreate(subXID)
	cleanup := func() {
		if parentCreated && b.isEmptyTransaction(parent) {
			b.detachActive(parent)
		}
		if subCreated && b.isEmptyTransaction(sub) {
			b.detachActive(sub)
		}
	}

	for cur := parent; cur != nil; cur = cur.parent {
		if cur == sub {
			cleanup()
			return fmt.Errorf("%w: %s is an ancestor of %s", ErrCycle, subXID, parentXID)
		}
	}
	if sub.parent == parent {
		return nil
	}
	if sub.parent != nil {
		delete(sub.parent.children, sub.xid)
	}
	sub.parent = parent
	parent.children[sub.xid] = sub
	return nil
}

func (b *Buffer) isEmptyTransaction(t *transaction) bool {
	return t != nil &&
		len(t.records) == 0 &&
		len(t.spillSegs) == 0 &&
		len(t.children) == 0 &&
		t.parent == nil
}

// Commit finalises the top-level transaction containing xid.  If xid is a
// subtransaction, its root transaction is committed (subtransactions do not
// have independent commit records in PostgreSQL).  Committed transactions are
// emitted by Next in ascending CommitLSN order.
func (b *Buffer) Commit(xid XID, commitLSN LSN) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	b.noteLSN(commitLSN)
	t := b.txns[xid]
	if t == nil {
		return nil
	}
	root := t
	for root.parent != nil {
		root = root.parent
	}

	nodes := b.collectTree(root)
	memSources := make([][]record, 0, len(nodes))
	segments := make([]spillSegment, 0)
	firstLSN := commitLSN
	haveFirst := false
	changeCount := 0

	for _, node := range nodes {
		if node.hasFirst && (!haveFirst || node.firstLSN < firstLSN) {
			firstLSN = node.firstLSN
			haveFirst = true
		}
		changeCount += len(node.records)
		for _, seg := range node.spillSegs {
			changeCount += seg.count
			segments = append(segments, seg)
		}
		if len(node.records) > 0 {
			memSources = append(memSources, node.records)
		}
		b.detachActive(node)
		node.records = nil
		node.spillSegs = nil
		node.children = nil
		node.parent = nil
	}

	if commitLSN <= b.confirmedFlush {
		if err := b.freeSegments(segments); err != nil {
			return err
		}
		b.refreshRestart()
		return nil
	}
	if changeCount == 0 {
		// A transaction whose only changes belonged to aborted subtransactions
		// has nothing to replicate.  Do not manufacture an empty output txn.
		if err := b.freeSegments(segments); err != nil {
			return err
		}
		b.refreshRestart()
		return nil
	}

	b.readySeq++
	c := &Committed{
		XID:         root.xid,
		CommitLSN:   commitLSN,
		FirstLSN:    firstLSN,
		ChangeCount: changeCount,
		memSources:  memSources,
		segments:    segments,
		order:       b.readySeq,
	}
	heapPushCommitted(&b.ready, c)
	b.refreshRestart()
	return nil
}

// Abort discards the entire top-level transaction tree containing xid.  It
// never emits changes and releases every in-memory and spilled change.
func (b *Buffer) Abort(xid XID) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	t := b.txns[xid]
	if t == nil {
		return nil
	}
	root := t
	for root.parent != nil {
		root = root.parent
	}
	nodes := b.collectTree(root)
	var segments []spillSegment
	for _, node := range nodes {
		segments = append(segments, node.spillSegs...)
		b.detachActive(node)
		node.records = nil
		node.spillSegs = nil
		node.children = nil
		node.parent = nil
	}
	if err := b.freeSegments(segments); err != nil {
		return err
	}
	b.refreshRestart()
	return nil
}

// SubAbort implements ROLLBACK TO SAVEPOINT.  The subtree rooted at xid is
// discarded; its parent and live siblings remain untouched.  Calling SubAbort
// on a top-level xid is equivalent to Abort.
func (b *Buffer) SubAbort(xid XID) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	t := b.txns[xid]
	if t == nil {
		return nil
	}
	if t.parent == nil {
		return b.Abort(xid)
	}
	parent := t.parent
	delete(parent.children, t.xid)
	t.parent = nil

	nodes := b.collectTree(t)
	var segments []spillSegment
	for _, node := range nodes {
		segments = append(segments, node.spillSegs...)
		b.detachActive(node)
		node.records = nil
		node.spillSegs = nil
		node.children = nil
		node.parent = nil
	}
	if err := b.freeSegments(segments); err != nil {
		return err
	}
	b.refreshRestart()
	return nil
}

func (b *Buffer) collectTree(root *transaction) []*transaction {
	out := make([]*transaction, 0, 4)
	stack := []*transaction{root}
	for len(stack) > 0 {
		t := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		out = append(out, t)
		for _, child := range t.children {
			stack = append(stack, child)
		}
	}
	return out
}

// detachActive removes a transaction from the active forest, memory heap and
// restart watermark heap.  It does not release spill blocks: the caller either
// transfers them to a Committed output or frees them explicitly.
func (b *Buffer) detachActive(t *transaction) {
	if b.txns[t.xid] == t {
		delete(b.txns, t.xid)
	}
	b.memHeapRemove(t)
	b.firstHeapRemove(t)
	b.activeMem -= t.memBytes
	if b.activeMem < 0 {
		b.activeMem = 0
	}
	t.memBytes = 0
}

// SetConfirmedFlushLSN advances the downstream acknowledgement watermark.
// Pending committed transactions at or below the new watermark are discarded.
func (b *Buffer) SetConfirmedFlushLSN(lsn LSN) error {
	if err := b.ensureOpen(); err != nil {
		return err
	}
	if lsn < b.confirmedFlush {
		return fmt.Errorf("%w: %s < %s", ErrWatermarkRegression, lsn, b.confirmedFlush)
	}
	b.confirmedFlush = lsn
	b.pruneRetained()
	for b.ready.Len() > 0 && b.ready[0].CommitLSN <= lsn {
		c := heapPopCommitted(&b.ready)
		if err := b.discardReady(c); err != nil {
			return err
		}
	}
	b.refreshRestart()
	return nil
}

func (b *Buffer) discardReady(c *Committed) error {
	c.memSources = nil
	return b.freeSegments(c.segments)
}

// Next returns the ready committed transaction with the smallest CommitLSN.
// Transactions at or below ConfirmedFlushLSN are skipped.  The caller must
// consume the transaction with Next/Changes or release it with Close.
func (b *Buffer) Next() (*Committed, bool, error) {
	if err := b.ensureOpen(); err != nil {
		return nil, false, err
	}
	for b.ready.Len() > 0 {
		c := heapPopCommitted(&b.ready)
		if c.CommitLSN <= b.confirmedFlush {
			if err := b.discardReady(c); err != nil {
				return nil, false, err
			}
			continue
		}
		iter, err := newMergeIterator(c.memSources, c.segments, b.store)
		if err != nil {
			b.retained = append(b.retained, retainedOutput{firstLSN: c.FirstLSN, commitLSN: c.CommitLSN})
			_ = b.freeSegments(c.segments)
			c.segments = nil
			c.memSources = nil
			b.refreshRestart()
			return nil, false, err
		}
		c.buf = b
		c.iter = iter
		b.outputs[c] = struct{}{}
		return c, true, nil
	}
	return nil, false, nil
}

// releaseOutput is called by Committed when it is consumed or closed.
func (b *Buffer) releaseOutput(c *Committed, complete bool) error {
	delete(b.outputs, c)
	err := b.freeSegments(c.segments)
	c.segments = nil
	c.memSources = nil
	if complete && c.CommitLSN > b.confirmedFlush {
		b.confirmedFlush = c.CommitLSN
		b.pruneRetained()
	} else if !complete && c.CommitLSN > b.confirmedFlush {
		b.retained = append(b.retained, retainedOutput{firstLSN: c.FirstLSN, commitLSN: c.CommitLSN})
	}
	b.refreshRestart()
	return err
}

func (b *Buffer) freeSegments(segments []spillSegment) error {
	var firstErr error
	for _, seg := range segments {
		if seg.id == "" || seg.count == 0 {
			continue
		}
		if err := b.store.Delete(seg.id); err != nil {
			if firstErr == nil {
				firstErr = err
			}
			continue
		}
		b.spilledBytes -= seg.bytes
		b.spillBlocks--
	}
	if b.spilledBytes < 0 {
		b.spilledBytes = 0
	}
	if b.spillBlocks < 0 {
		b.spillBlocks = 0
	}
	return firstErr
}

func (b *Buffer) refreshRestart() {
	target := LSN(0)
	constrained := false
	consider := func(lsn LSN) {
		if !constrained || lsn < target {
			target = lsn
			constrained = true
		}
	}
	if b.firstHeap.Len() > 0 {
		consider(b.firstHeap[0].firstLSN)
	}
	for _, c := range b.ready {
		consider(c.FirstLSN)
	}
	for c := range b.outputs {
		consider(c.FirstLSN)
	}
	for _, r := range b.retained {
		consider(r.firstLSN)
	}
	if !constrained {
		target = b.lastSeenLSN
		if b.confirmedFlush > target {
			target = b.confirmedFlush
		}
	}
	if target > b.restartLSN {
		b.restartLSN = target
	}
}

func (b *Buffer) pruneRetained() {
	if len(b.retained) == 0 {
		return
	}
	kept := b.retained[:0]
	for _, r := range b.retained {
		if r.commitLSN > b.confirmedFlush {
			kept = append(kept, r)
		}
	}
	b.retained = kept
}

// Close aborts all active transactions and releases all spill blocks.  It is
// safe to call more than once.
func (b *Buffer) Close() error {
	if b.closed {
		return nil
	}
	b.closed = true

	outputs := make([]*Committed, 0, len(b.outputs))
	for c := range b.outputs {
		outputs = append(outputs, c)
	}
	for _, c := range outputs {
		_ = c.Close()
	}

	var segments []spillSegment
	for _, t := range b.txns {
		segments = append(segments, t.spillSegs...)
	}
	b.txns = make(map[XID]*transaction)
	b.memHeap = nil
	b.firstHeap = nil
	b.activeMem = 0

	for b.ready.Len() > 0 {
		c := heapPopCommitted(&b.ready)
		segments = append(segments, c.segments...)
		c.segments = nil
		c.memSources = nil
	}
	err := b.freeSegments(segments)
	if b.ownsStore {
		if closer, ok := b.store.(interface{ Close() error }); ok {
			if cerr := closer.Close(); cerr != nil && err == nil {
				err = cerr
			}
		}
	}
	return err
}

// Local aliases keep container/heap usage in this file readable.
func heapPushFirst(h *firstHeap, t *transaction) { heap.Push(h, t) }
func heapPushCommitted(h *committedHeap, c *Committed) {
	heap.Push(h, c)
}
func heapPopCommitted(h *committedHeap) *Committed { return heap.Pop(h).(*Committed) }
