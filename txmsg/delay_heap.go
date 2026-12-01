package txmsg

import "container/heap"

type retryItem struct {
	sequence int
	deadline int64
	pending  *pendingDelivery
}

type retryHeap []*retryItem

func (h retryHeap) Len() int { return len(h) }

func (h retryHeap) Less(i, j int) bool {
	if h[i].deadline != h[j].deadline {
		return h[i].deadline < h[j].deadline
	}
	return h[i].sequence < h[j].sequence
}

func (h retryHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }

func (h *retryHeap) Push(x any) { *h = append(*h, x.(*retryItem)) }

func (h *retryHeap) Pop() any {
	old := *h
	n := len(old)
	item := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return item
}

// delayQueue is a min-heap ordered by retry deadline with FIFO tie-breaking.
type delayQueue struct {
	items *retryHeap
	seq   int
}

func newDelayQueue() *delayQueue {
	h := &retryHeap{}
	heap.Init(h)
	return &delayQueue{items: h}
}

func (q *delayQueue) push(p *pendingDelivery, deadlineUnixNano int64) {
	q.seq++
	heap.Push(q.items, &retryItem{
		sequence: q.seq,
		deadline: deadlineUnixNano,
		pending:  p,
	})
}

func (q *delayQueue) peek() *retryItem {
	if q.items.Len() == 0 {
		return nil
	}
	return (*q.items)[0]
}

func (q *delayQueue) popDue(nowUnixNano int64) []*pendingDelivery {
	var due []*pendingDelivery
	for q.items.Len() > 0 {
		head := (*q.items)[0]
		if head.deadline > nowUnixNano {
			break
		}
		due = append(due, heap.Pop(q.items).(*retryItem).pending)
	}
	return due
}

func (q *delayQueue) len() int { return q.items.Len() }
