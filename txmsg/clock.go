package txmsg

import (
	"context"
	"sync"
	"time"
)

// Clock abstracts time so timeout and retry scheduling can be driven
// deterministically in tests.
type Clock interface {
	Now() time.Time
	// After returns a channel that receives the current clock time once the
	// given duration has elapsed.
	After(d time.Duration) <-chan time.Time
	// Sleep blocks until the duration elapses or ctx is canceled. It returns
	// nil on timeout and ctx.Err() on cancellation.
	Sleep(ctx context.Context, d time.Duration) error
}

// RealClock delegates to the standard library wall clock.
type RealClock struct{}

// NewRealClock returns a Clock backed by time.Now and real timers.
func NewRealClock() RealClock { return RealClock{} }

func (RealClock) Now() time.Time { return time.Now() }

func (RealClock) After(d time.Duration) <-chan time.Time { return time.After(d) }

func (RealClock) Sleep(ctx context.Context, d time.Duration) error {
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-timer.C:
		return nil
	}
}

type fakeTimer struct {
	id       uint64
	deadline time.Time
	ch       chan time.Time
	// canceled reports that the waiter gave up (context cancellation), so the
	// timer must never fire.
	canceled bool
}

// FakeClock is a manually advanced clock. Timers only fire when Advance moves
// the clock past their deadline, which makes timeout and back-off logic
// fully deterministic under tests.
type FakeClock struct {
	mu     sync.Mutex
	now    time.Time
	nextID uint64
	timers map[uint64]*fakeTimer
}

// NewFakeClock returns a fake clock anchored at the given start time.
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{now: start, timers: make(map[uint64]*fakeTimer)}
}

// Now reports the simulated current time.
func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// After schedules a timer relative to the simulated current time.
func (c *FakeClock) After(d time.Duration) <-chan time.Time {
	c.mu.Lock()
	c.nextID++
	t := &fakeTimer{
		id:       c.nextID,
		deadline: c.now.Add(d),
		ch:       make(chan time.Time, 1),
	}
	c.timers[t.id] = t
	due := !c.now.Before(t.deadline)
	if due {
		delete(c.timers, t.id)
	}
	c.mu.Unlock()
	if due {
		t.ch <- c.now
	}
	return t.ch
}

// Sleep blocks until the simulated clock has advanced by d, or ctx is
// canceled. It returns ctx.Err() when canceled.
func (c *FakeClock) Sleep(ctx context.Context, d time.Duration) error {
	ch := c.After(d)
	select {
	case <-ctx.Done():
		c.cancel(ch)
		return ctx.Err()
	case <-ch:
		return nil
	}
}

// cancel detaches a timer whose waiter has stopped listening, so a later
// Advance cannot block delivering into an abandoned channel.
func (c *FakeClock) cancel(ch <-chan time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	for id, t := range c.timers {
		if t.ch == ch {
			t.canceled = true
			delete(c.timers, id)
		}
	}
}

// Advance moves the clock forward by d and fires every due timer exactly
// once, in deadline order. Firing is non-blocking: timer channels are
// buffered so advances never deadlock when nobody is listening yet.
func (c *FakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.now = c.now.Add(d)
	fired := make([]*fakeTimer, 0)
	for id, t := range c.timers {
		if !t.canceled && !c.now.Before(t.deadline) {
			fired = append(fired, t)
			delete(c.timers, id)
		}
	}
	c.mu.Unlock()

	for _, t := range fired {
		now := c.Now()
		t.ch <- now
	}
}

// PendingTimers reports how many timers have been scheduled but not fired.
func (c *FakeClock) PendingTimers() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.timers)
}
