package siptrans

import (
	"container/heap"
	"time"
)

// TimerID identifies the RFC 3261 / RFC 6026 transaction timers.
type TimerID string

// RFC 3261 timers A-K and RFC 6026 timers L and M.
const (
	TimerA TimerID = "A" // INVITE request retransmit (client, unreliable only)
	TimerB TimerID = "B" // INVITE client transaction timeout, 64*T1
	TimerC TimerID = "C" // proxy INVITE client transaction timeout (optional)
	TimerD TimerID = "D" // INVITE client Completed wait, >32s unreliable / 0 reliable
	TimerE TimerID = "E" // non-INVITE request retransmit (client, unreliable only)
	TimerF TimerID = "F" // non-INVITE client transaction timeout, 64*T1
	TimerG TimerID = "G" // INVITE response retransmit (server, unreliable only)
	TimerH TimerID = "H" // INVITE server ACK wait timeout, 64*T1
	TimerI TimerID = "I" // INVITE server Confirmed wait, T4 unreliable / 0 reliable
	TimerJ TimerID = "J" // non-INVITE server Completed wait, 64*T1 unreliable / 0 reliable
	TimerK TimerID = "K" // non-INVITE client Completed wait, T4 unreliable / 0 reliable
	TimerL TimerID = "L" // RFC 6026 INVITE server Accepted wait, 64*T1
	TimerM TimerID = "M" // RFC 6026 INVITE client Accepted wait, 64*T1
)

// Timer is a handle to a scheduled virtual timer.
type Timer struct {
	ID        TimerID
	fireAt    time.Duration
	seq       uint64
	fn        func()
	cancelled bool
}

// Cancel prevents the timer from firing. Cancelling an already fired or
// cancelled timer is a no-op.
func (t *Timer) Cancel() {
	if t != nil {
		t.cancelled = true
	}
}

// Clock is a deterministic virtual clock that drives all transaction
// timers. Time only advances when Advance is called, which makes the
// full retransmission and absorption behaviour testable without real
// sleeps.
type Clock struct {
	now  time.Duration
	seq  uint64
	heap timerHeap
}

// NewClock returns a virtual clock starting at time zero.
func NewClock() *Clock { return &Clock{} }

// Now returns the current virtual time.
func (c *Clock) Now() time.Duration { return c.now }

// Pending returns the number of scheduled (not yet fired) timers.
func (c *Clock) Pending() int { return c.heap.Len() }

// Schedule arranges for fn to run when the virtual clock advances past
// now+after. A non-positive delay fires fn synchronously; this is how
// the zero-valued timers D, I and K behave on reliable transports.
func (c *Clock) Schedule(after time.Duration, id TimerID, fn func()) *Timer {
	t := &Timer{ID: id, fireAt: c.now + after, seq: c.seq, fn: fn}
	c.seq++
	if after <= 0 {
		t.cancelled = true
		t.fn()
		return t
	}
	heap.Push(&c.heap, t)
	return t
}

// Advance moves the virtual clock forward by d, firing every timer
// whose deadline falls within the window, in deadline order. Timers
// scheduled by a firing timer (e.g. a retransmission timer rescheduling
// itself) fire within the same Advance if their deadline allows.
func (c *Clock) Advance(d time.Duration) {
	target := c.now + d
	for c.heap.Len() > 0 && c.heap[0].fireAt <= target {
		t := heap.Pop(&c.heap).(*Timer)
		if t.cancelled {
			continue
		}
		c.now = t.fireAt
		t.fn()
	}
	c.now = target
}

type timerHeap []*Timer

func (h timerHeap) Len() int { return len(h) }

func (h timerHeap) Less(i, j int) bool {
	if h[i].fireAt != h[j].fireAt {
		return h[i].fireAt < h[j].fireAt
	}
	return h[i].seq < h[j].seq
}

func (h timerHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }

func (h *timerHeap) Push(x any) { *h = append(*h, x.(*Timer)) }

func (h *timerHeap) Pop() any {
	old := *h
	n := len(old)
	t := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return t
}
