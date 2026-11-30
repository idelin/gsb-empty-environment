package xdsclient

import (
	"sync"
	"time"
)

// Clock abstracts time so TTL behavior is fully testable.
type Clock interface {
	Now() time.Time
	AfterFunc(d time.Duration, fn func()) Timer
}

// Timer is the handle returned by Clock.AfterFunc.
type Timer interface {
	Stop() bool
}

// SystemClock is the production Clock backed by the standard library.
type SystemClock struct{}

// NewSystemClock returns a Clock driven by wall-clock time.
func NewSystemClock() SystemClock { return SystemClock{} }

func (SystemClock) Now() time.Time { return time.Now() }

func (SystemClock) AfterFunc(d time.Duration, fn func()) Timer {
	return time.AfterFunc(d, fn)
}

type fakeTimer struct {
	fc       *FakeClock
	id       uint64
	deadline time.Time
	fn       func()
	stopped  bool
}

func (t *fakeTimer) Stop() bool {
	t.fc.mu.Lock()
	defer t.fc.mu.Unlock()
	wasActive := !t.stopped
	t.stopped = true
	return wasActive
}

// FakeClock is a deterministic Clock for tests. Timers only fire when the
// clock is advanced explicitly.
type FakeClock struct {
	mu     sync.Mutex
	now    time.Time
	timers map[uint64]*fakeTimer
	nextID uint64
}

// NewFakeClock returns a FakeClock anchored at the given time.
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{
		now:    start,
		timers: make(map[uint64]*fakeTimer),
	}
}

// Now returns the fake current time.
func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// AfterFunc schedules fn after d fake-time units.
func (c *FakeClock) AfterFunc(d time.Duration, fn func()) Timer {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.nextID++
	t := &fakeTimer{
		fc:       c,
		id:       c.nextID,
		deadline: c.now.Add(d),
		fn:       fn,
	}
	c.timers[t.id] = t
	return t
}

// Advance moves the fake clock forward by d, running every timer whose
// deadline has been reached. Timers scheduled by fired callbacks are run in
// the same Advance call if they are already due.
func (c *FakeClock) Advance(d time.Duration) {
	for {
		c.mu.Lock()
		c.now = c.now.Add(d)
		d = 0
		var due []*fakeTimer
		for _, t := range c.timers {
			if !t.stopped && !t.deadline.After(c.now) {
				due = append(due, t)
			}
		}
		if len(due) == 0 {
			c.mu.Unlock()
			return
		}
		for _, t := range due {
			t.stopped = true
			delete(c.timers, t.id)
		}
		c.mu.Unlock()

		for _, t := range due {
			t.fn()
		}
	}
}
