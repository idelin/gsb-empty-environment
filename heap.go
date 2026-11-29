package reorderbuffer

import "container/heap"

// transaction is one xid in the in-flight transaction forest.  Subtransactions
// remain individually represented so that SubAbort can remove a subtree
// without disturbing the parent or siblings.
type transaction struct {
	xid XID

	parent   *transaction
	children map[XID]*transaction

	records []record

	hasFirst  bool
	firstLSN  LSN
	firstSeq  uint64
	memBytes  int64
	spillSegs []spillSegment

	memIndex   int
	firstIndex int
}

func newTransaction(xid XID) *transaction {
	return &transaction{
		xid:        xid,
		children:   make(map[XID]*transaction),
		memIndex:   -1,
		firstIndex: -1,
	}
}

// txnMemHeap is a max-heap by in-memory transaction size.  The heap is used to
// implement "spill the largest transaction first" without scanning all active
// transactions.
type txnMemHeap []*transaction

func (h txnMemHeap) Len() int { return len(h) }
func (h txnMemHeap) Less(i, j int) bool {
	if h[i].memBytes != h[j].memBytes {
		return h[i].memBytes > h[j].memBytes
	}
	return h[i].xid < h[j].xid
}
func (h txnMemHeap) Swap(i, j int) {
	h[i], h[j] = h[j], h[i]
	h[i].memIndex = i
	h[j].memIndex = j
}
func (h *txnMemHeap) Push(x any) {
	t := x.(*transaction)
	t.memIndex = len(*h)
	*h = append(*h, t)
}
func (h *txnMemHeap) Pop() any {
	old := *h
	n := len(old)
	t := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	t.memIndex = -1
	return t
}

func (b *Buffer) memHeapPush(t *transaction) {
	heap.Push(&b.memHeap, t)
}

func (b *Buffer) memHeapFix(t *transaction) {
	if t.memIndex >= 0 {
		heap.Fix(&b.memHeap, t.memIndex)
	}
}

func (b *Buffer) memHeapRemove(t *transaction) {
	if t.memIndex >= 0 {
		heap.Remove(&b.memHeap, t.memIndex)
	}
}

// firstHeap is a min-heap of active transactions keyed by the LSN of their
// first change.  Its root is the active-transaction watermark used by
// RestartLSN.
type firstHeap []*transaction

func (h firstHeap) Len() int { return len(h) }
func (h firstHeap) Less(i, j int) bool {
	if h[i].firstLSN != h[j].firstLSN {
		return h[i].firstLSN < h[j].firstLSN
	}
	return h[i].firstSeq < h[j].firstSeq
}
func (h firstHeap) Swap(i, j int) {
	h[i], h[j] = h[j], h[i]
	h[i].firstIndex = i
	h[j].firstIndex = j
}
func (h *firstHeap) Push(x any) {
	t := x.(*transaction)
	t.firstIndex = len(*h)
	*h = append(*h, t)
}
func (h *firstHeap) Pop() any {
	old := *h
	n := len(old)
	t := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	t.firstIndex = -1
	return t
}

func (b *Buffer) firstHeapFix(t *transaction) {
	if t.firstIndex >= 0 {
		heap.Fix(&b.firstHeap, t.firstIndex)
	}
}

func (b *Buffer) firstHeapRemove(t *transaction) {
	if t.firstIndex >= 0 {
		heap.Remove(&b.firstHeap, t.firstIndex)
	}
}

// committedHeap orders ready transactions by (commitLSN, completion order).
type committedHeap []*Committed

func (h committedHeap) Len() int { return len(h) }
func (h committedHeap) Less(i, j int) bool {
	if h[i].CommitLSN != h[j].CommitLSN {
		return h[i].CommitLSN < h[j].CommitLSN
	}
	return h[i].order < h[j].order
}
func (h committedHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *committedHeap) Push(x any)   { *h = append(*h, x.(*Committed)) }
func (h *committedHeap) Pop() any {
	old := *h
	n := len(old)
	x := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return x
}
