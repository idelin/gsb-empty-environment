package resize

import (
	"container/heap"
	"time"
)

// DeferredItem is one resize request waiting for node capacity. The queue is
// ordered by Priority descending and then by submission sequence ascending
// (strict priority with FIFO tie-break).
type DeferredItem struct {
	Request    ResizeRequest
	Status     *ResizeStatus
	Priority   int
	Seq        uint64
	EnqueuedAt time.Time
	WaitCount  int
	index      int
	canceled   bool
}

// PriorityQueue is a max-priority heap.
type PriorityQueue struct {
	items []*DeferredItem
}

func NewPriorityQueue() *PriorityQueue {
	q := &PriorityQueue{}
	heap.Init(q)
	return q
}

func (q *PriorityQueue) Len() int { return len(q.items) }

func (q *PriorityQueue) Less(i, j int) bool {
	a, b := q.items[i], q.items[j]
	if a.Priority != b.Priority {
		return a.Priority > b.Priority // higher priority first
	}
	return a.Seq < b.Seq // earlier submission first
}

func (q *PriorityQueue) Swap(i, j int) {
	q.items[i], q.items[j] = q.items[j], q.items[i]
	q.items[i].index = i
	q.items[j].index = j
}

func (q *PriorityQueue) Push(x any) {
	item := x.(*DeferredItem)
	item.index = len(q.items)
	q.items = append(q.items, item)
}

func (q *PriorityQueue) Pop() any {
	n := len(q.items)
	item := q.items[n-1]
	q.items[n-1] = nil
	q.items = q.items[:n-1]
	if item != nil {
		item.index = -1
	}
	return item
}

// PushItem enqueues an item.
func (q *PriorityQueue) PushItem(item *DeferredItem) { heap.Push(q, item) }

// PopItem removes and returns the highest-priority item.
func (q *PriorityQueue) PopItem() *DeferredItem {
	if q.Len() == 0 {
		return nil
	}
	return heap.Pop(q).(*DeferredItem)
}

// Remove removes an arbitrary item (used when a pod disappears while queued).
func (q *PriorityQueue) Remove(item *DeferredItem) {
	if item == nil || item.index < 0 || item.index >= len(q.items) {
		return
	}
	heap.Remove(q, item.index)
}

// Peek returns the highest-priority item without removing it.
func (q *PriorityQueue) Peek() *DeferredItem {
	if q.Len() == 0 {
		return nil
	}
	return q.items[0]
}

// Items returns the queue in priority order (a copy of the pointers; the
// slice is a snapshot for read-only inspection).
func (q *PriorityQueue) Items() []*DeferredItem {
	out := make([]*DeferredItem, len(q.items))
	copy(out, q.items)
	// heap order is not sorted; sort a copy for stable inspection.
	sorted := make([]*DeferredItem, len(out))
	copy(sorted, out)
	for i := 0; i < len(sorted); i++ {
		for j := i + 1; j < len(sorted); j++ {
			if q.LessValue(sorted[j], sorted[i]) {
				sorted[i], sorted[j] = sorted[j], sorted[i]
			}
		}
	}
	return sorted
}

// LessValue exposes the ordering for inspection sorting.
func (q *PriorityQueue) LessValue(a, b *DeferredItem) bool {
	if a.Priority != b.Priority {
		return a.Priority > b.Priority
	}
	return a.Seq < b.Seq
}

// RemoveForPod removes all queued items belonging to podKey and returns them.
func (q *PriorityQueue) RemoveForPod(podKey string) []*DeferredItem {
	var removed []*DeferredItem
	for _, item := range q.Items() {
		if item.Request.PodKey == podKey && !item.canceled {
			q.Remove(item)
			item.canceled = true
			removed = append(removed, item)
		}
	}
	return removed
}
