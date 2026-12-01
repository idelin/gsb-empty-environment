package workqueue

import (
	"sync"
	"time"
)

// Clock abstracts the time source and timer scheduling used by the queue.
// Tests can replace it with VirtualClock to make delayed and rate-limited
// behavior deterministic.
type Clock interface {
	Now() time.Time
	AfterFunc(delay time.Duration, fn func()) Timer
}

// Timer is a cancelable scheduled callback.
type Timer interface {
	Stop() bool
}

// SystemClock uses the real wall clock and time.AfterFunc.
type SystemClock struct{}

func (SystemClock) Now() time.Time { return time.Now() }

func (SystemClock) AfterFunc(delay time.Duration, fn func()) Timer {
	return time.AfterFunc(delay, fn)
}

// VirtualClock is a deterministic clock whose time only advances when Advance
// is called. Due callbacks are executed synchronously by Advance in deadline
// and insertion order.
type VirtualClock struct {
	mu     sync.Mutex
	now    time.Time
	nextID uint64
	timers map[uint64]*virtualTimer
}

type virtualTimer struct {
	id     uint64
	at     time.Time
	fn     func()
	active bool
	clock  *VirtualClock
}

// NewVirtualClock creates a virtual clock anchored at now. The zero time is
// replaced with the Unix epoch in UTC.
func NewVirtualClock(now time.Time) *VirtualClock {
	if now.IsZero() {
		now = time.Unix(0, 0).UTC()
	}
	return &VirtualClock{
		now:    now,
		timers: make(map[uint64]*virtualTimer),
	}
}

func (c *VirtualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *VirtualClock) AfterFunc(delay time.Duration, fn func()) Timer {
	if delay < 0 {
		delay = 0
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	c.nextID++
	timer := &virtualTimer{
		id:     c.nextID,
		at:     c.now.Add(delay),
		fn:     fn,
		active: true,
		clock:  c,
	}
	c.timers[timer.id] = timer
	return timer
}

func (t *virtualTimer) Stop() bool {
	c := t.clock
	c.mu.Lock()
	defer c.mu.Unlock()
	if !t.active {
		return false
	}
	t.active = false
	delete(c.timers, t.id)
	return true
}

// PendingCount returns the number of timers that have not fired or been
// stopped.
func (c *VirtualClock) PendingCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.timers)
}

// NextDeadline returns the earliest pending deadline.
func (c *VirtualClock) NextDeadline() (time.Time, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	var next *virtualTimer
	for _, timer := range c.timers {
		if !timer.active {
			continue
		}
		if next == nil || timer.at.Before(next.at) ||
			(timer.at.Equal(next.at) && timer.id < next.id) {
			next = timer
		}
	}
	if next == nil {
		return time.Time{}, false
	}
	return next.at, true
}

// Advance moves virtual time forward by delay and fires every timer whose
// deadline is reached. Callbacks scheduled at or before the resulting time
// are also fired before Advance returns.
func (c *VirtualClock) Advance(delay time.Duration) {
	if delay < 0 {
		return
	}
	target := c.Now().Add(delay)

	for {
		c.mu.Lock()
		var due *virtualTimer
		for _, timer := range c.timers {
			if !timer.active {
				continue
			}
			if due == nil || timer.at.Before(due.at) ||
				(timer.at.Equal(due.at) && timer.id < due.id) {
				due = timer
			}
		}

		if due == nil || due.at.After(target) {
			c.now = target
			c.mu.Unlock()
			return
		}

		c.now = due.at
		due.active = false
		delete(c.timers, due.id)
		fn := due.fn
		c.mu.Unlock()

		fn()
	}
}
