package affinitysched

// readyHeap orders globally ready tasks by dispatch priority.
//
// The priority combines unfinished-dependency weight and input-byte weight:
// a task whose upstream fan-in was larger and whose input footprint is heavier
// is serviced first, so expensive inputs are not left cold behind light work.
type readyHeap []*taskState

func (h readyHeap) Len() int { return len(h) }

func (h readyHeap) Less(i, j int) bool {
	a, b := h[i], h[j]
	pa, pb := readyScore(a), readyScore(b)
	if pa != pb {
		return pa > pb
	}
	if a.readyAt != b.readyAt {
		return a.readyAt < b.readyAt
	}
	if a.seq != b.seq {
		return a.seq < b.seq
	}
	return a.spec.ID < b.spec.ID
}

func (h readyHeap) Swap(i, j int) {
	h[i], h[j] = h[j], h[i]
	h[i].heapIdx = i
	h[j].heapIdx = j
}

func (h *readyHeap) Push(x any) {
	t := x.(*taskState)
	t.heapIdx = len(*h)
	*h = append(*h, t)
}

func (h *readyHeap) Pop() any {
	old := *h
	n := len(old)
	t := old[n-1]
	old[n-1] = nil
	t.heapIdx = -1
	*h = old[:n-1]
	return t
}

// runningHeap orders executing tasks by earliest completion time.
type runningHeap []*taskState

func (h runningHeap) Len() int { return len(h) }

func (h runningHeap) Less(i, j int) bool {
	a, b := h[i], h[j]
	if a.finish != b.finish {
		return a.finish < b.finish
	}
	return a.spec.ID < b.spec.ID
}

func (h runningHeap) Swap(i, j int) {
	h[i], h[j] = h[j], h[i]
}

func (h *runningHeap) Push(x any) {
	*h = append(*h, x.(*taskState))
}

func (h *runningHeap) Pop() any {
	old := *h
	n := len(old)
	t := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return t
}
