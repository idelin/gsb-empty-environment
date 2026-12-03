package alua

import (
	"context"
	"sort"
)

// ioRequest is the internal queue entry. Its seq is the global submission
// order and is preserved across retries/replays: a request that was already
// submitted always precedes every later request whose LBA range overlaps it.
type ioRequest struct {
	req  *Request
	seq  uint64
	ctx  context.Context
	done chan struct{}

	finished bool
	result   *Result
	err      error

	pathID   string
	pgid     int
	tier     RouteTier
	attempts int
}

// insertQueueSortedLocked inserts ir into the pending queue keeping seq
// ascending. Replayed requests re-enter at their original sequence position,
// which is what keeps overlapping writes ordered across a path switch.
func (m *Manager) insertQueueSortedLocked(ir *ioRequest) {
	idx := sort.Search(len(m.queue), func(i int) bool {
		return m.queue[i].seq >= ir.seq
	})
	m.queue = append(m.queue, nil)
	copy(m.queue[idx+1:], m.queue[idx:])
	m.queue[idx] = ir
}

// removeRequestLocked removes ir from either the pending queue or the active
// set. It is used by cancellation/timeout paths.
func (m *Manager) removeRequestLocked(ir *ioRequest) {
	for i, q := range m.queue {
		if q == ir {
			m.queue = append(m.queue[:i], m.queue[i+1:]...)
			return
		}
	}
	delete(m.active, ir.seq)
}

// eligibleLocked reports whether ir may be dispatched now.
//
// Ordering rule (the core strict-order guarantee for overlapping writes):
//   - no currently active request may overlap ir's LBA range;
//   - no earlier-submitted (smaller seq) still-queued request may overlap
//     ir's range.
//
// Because a failed in-flight request is requeued with its original seq, every
// later overlapping write stays behind it until its replay is acknowledged.
// Non-overlapping requests are independent and may dispatch concurrently.
func (m *Manager) eligibleLocked(ir *ioRequest) bool {
	for _, earlier := range m.queue {
		if earlier.seq >= ir.seq {
			break
		}
		if earlier.req.Overlaps(ir.req) {
			return false
		}
	}
	for _, active := range m.active {
		if active.req.Overlaps(ir.req) {
			return false
		}
	}
	return true
}
