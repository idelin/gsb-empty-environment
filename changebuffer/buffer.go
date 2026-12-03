package changebuffer

import (
	"math"
	"sort"
)

// pagePending aggregates buffered increments for one leaf page.
type pagePending struct {
	count int
	cost  int // sum of Op.PageCost (Insert footprints) not yet merged
	bytes int // rough in-buffer memory accounting
}

// BufferStats is a point-in-time summary of the Change Buffer.
type BufferStats struct {
	Ops        int
	Pages      int
	Bytes      int
	PageCost   int
	TreeHeight int
}

// ChangeBuffer is the ordered write-buffer tree. Increment operations are kept
// in an AVL tree keyed by (SpaceID, PageID, SeqNo) and additionally indexed by
// PageKey for admission accounting and per-page atomic extraction.
//
// The zero value is not usable; construct with [NewChangeBuffer].
type ChangeBuffer struct {
	tree  *opTree
	pages map[PageKey]*pagePending
	bytes int
}

// NewChangeBuffer creates an empty Change Buffer.
func NewChangeBuffer() *ChangeBuffer {
	return &ChangeBuffer{
		tree:  newOpTree(),
		pages: make(map[PageKey]*pagePending),
	}
}

// opBufferBytes is a rough memory estimate for one buffered op (node + key +
// payload + overhead), used for watermark/statistics only.
func opBufferBytes(op *Op) int { return 96 + len(op.Payload) }

// Add inserts an increment into the ordered tree and updates page accounting.
func (b *ChangeBuffer) Add(op *Op) {
	if b.pages == nil {
		b.pages = make(map[PageKey]*pagePending)
	}
	b.tree.insert(op)
	pk := op.PageKey()
	p := b.pages[pk]
	if p == nil {
		p = &pagePending{}
		b.pages[pk] = p
	}
	p.count++
	p.cost += op.PageCost()
	p.bytes += opBufferBytes(op)
	b.bytes += opBufferBytes(op)
}

// Len returns the total number of buffered operations.
func (b *ChangeBuffer) Len() int { return b.tree.size }

// Bytes returns the rough buffered memory footprint in bytes.
func (b *ChangeBuffer) Bytes() int { return b.bytes }

// PageCount returns the number of distinct pages holding buffered ops.
func (b *ChangeBuffer) PageCount() int { return len(b.pages) }

// HasPage reports whether pk has unmerged increments.
func (b *ChangeBuffer) HasPage(pk PageKey) bool {
	p, ok := b.pages[pk]
	return ok && p.count > 0
}

// PageOps returns the number of buffered ops for pk.
func (b *ChangeBuffer) PageOps(pk PageKey) int {
	if p, ok := b.pages[pk]; ok {
		return p.count
	}
	return 0
}

// PendingCost returns the summed physical page-space cost of buffered inserts
// for pk. It is the conservative estimate used by the admission filter.
func (b *ChangeBuffer) PendingCost(pk PageKey) int {
	if p, ok := b.pages[pk]; ok {
		return p.cost
	}
	return 0
}

// Pages returns all page keys with pending ops in sorted order.
func (b *ChangeBuffer) Pages() []PageKey {
	out := make([]PageKey, 0, len(b.pages))
	for pk, p := range b.pages {
		if p.count > 0 {
			out = append(out, pk)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

// All returns every buffered op in global (SpaceID, PageID, SeqNo) order.
func (b *ChangeBuffer) All() []*Op { return b.tree.all() }

// ExtractPage atomically removes and returns all pending ops for pk in strict
// ascending SeqNo order. The returned slice is the batch to Apply & Truncate
// onto the page before it is exposed to any scanner.
func (b *ChangeBuffer) ExtractPage(pk PageKey) []*Op {
	lo := OpKey{Space: pk.Space, Page: pk.Page, Seq: 0}
	hi := OpKey{Space: pk.Space, Page: pk.Page, Seq: math.MaxUint64}
	var ops []*Op
	b.tree.collectRange(lo, hi, &ops)
	for _, op := range ops {
		b.tree.delete(op.Key)
	}
	if p, ok := b.pages[pk]; ok {
		b.bytes -= p.bytes
		delete(b.pages, pk)
	}
	return ops
}

// Stats returns a snapshot of buffer counters.
func (b *ChangeBuffer) Stats() BufferStats {
	cost := 0
	for _, p := range b.pages {
		cost += p.cost
	}
	return BufferStats{
		Ops:        b.tree.size,
		Pages:      len(b.pages),
		Bytes:      b.bytes,
		PageCost:   cost,
		TreeHeight: b.tree.height(),
	}
}
