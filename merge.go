package reorderbuffer

import (
	"container/heap"
	"sort"
)

type recordIterator interface {
	Next() (record, bool, error)
	Close() error
}

type memoryRecordIterator struct {
	records []record
	pos     int
}

func (it *memoryRecordIterator) Next() (record, bool, error) {
	if it.pos >= len(it.records) {
		return record{}, false, nil
	}
	rec := it.records[it.pos]
	it.pos++
	return rec, true, nil
}

func (it *memoryRecordIterator) Close() error {
	it.records = nil
	return nil
}

// mergeIterator performs a k-way merge over the parent's and every live
// subtransaction's in-memory and spilled segments.  Every input is sorted by
// (LSN, ingestion sequence), which makes the output globally LSN-ordered while
// preserving original WAL order for equal LSNs.
type mergeIterator struct {
	iters     []recordIterator
	work      recordHeap
	closed    bool
	exhausted bool
}

func newMergeIterator(memSources [][]record, segments []spillSegment, store SpillStore) (*mergeIterator, error) {
	it := &mergeIterator{}
	closeAll := func() {
		for _, source := range it.iters {
			_ = source.Close()
		}
	}

	for _, records := range memSources {
		if len(records) == 0 {
			continue
		}
		sort.Slice(records, func(i, j int) bool {
			if records[i].change.LSN != records[j].change.LSN {
				return records[i].change.LSN < records[j].change.LSN
			}
			return records[i].seq < records[j].seq
		})
		it.iters = append(it.iters, &memoryRecordIterator{records: records})
	}
	for _, seg := range segments {
		if seg.count == 0 {
			continue
		}
		spillIt, err := newSpillRecordIterator(store, seg)
		if err != nil {
			closeAll()
			return nil, err
		}
		it.iters = append(it.iters, spillIt)
	}

	for _, source := range it.iters {
		rec, ok, err := source.Next()
		if err != nil {
			closeAll()
			return nil, err
		}
		if ok {
			heap.Push(&it.work, &iterEntry{iter: source, rec: rec})
		} else {
			_ = source.Close()
		}
	}
	return it, nil
}

func (it *mergeIterator) Next() (record, bool, error) {
	if it.closed || it.exhausted {
		return record{}, false, nil
	}
	if it.work.Len() == 0 {
		it.exhausted = true
		return record{}, false, nil
	}
	entry := heap.Pop(&it.work).(*iterEntry)
	rec := entry.rec

	next, ok, err := entry.iter.Next()
	if err != nil {
		_ = it.Close()
		return record{}, false, err
	}
	if ok {
		entry.rec = next
		heap.Push(&it.work, entry)
	} else {
		_ = entry.iter.Close()
	}
	return rec, true, nil
}

func (it *mergeIterator) Close() error {
	if it.closed {
		return nil
	}
	it.closed = true
	var firstErr error
	for _, source := range it.iters {
		if err := source.Close(); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	it.iters = nil
	it.work = nil
	return firstErr
}

type iterEntry struct {
	iter recordIterator
	rec  record
}

type recordHeap []*iterEntry

func (h recordHeap) Len() int { return len(h) }
func (h recordHeap) Less(i, j int) bool {
	if h[i].rec.change.LSN != h[j].rec.change.LSN {
		return h[i].rec.change.LSN < h[j].rec.change.LSN
	}
	return h[i].rec.seq < h[j].rec.seq
}
func (h recordHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *recordHeap) Push(x any)   { *h = append(*h, x.(*iterEntry)) }
func (h *recordHeap) Pop() any {
	old := *h
	n := len(old)
	x := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return x
}
