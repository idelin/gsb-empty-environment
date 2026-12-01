package gcra

import (
	"sync"
	"time"
)

// Clock provides the current time. Virtual clocks make scheduling tests exact
// and independent of wall-clock scheduling.
type Clock interface {
	Now() time.Time
}

// SystemClock uses the local wall clock.
type SystemClock struct{}

func (SystemClock) Now() time.Time { return timeNow() }

// FakeClock is a deterministic, mutex-protected clock for simulations.
type FakeClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewFakeClock creates a virtual clock starting at start. A zero start means
// the Unix epoch, whose UnixNano value is zero.
func NewFakeClock(start time.Time) *FakeClock {
	if start.IsZero() {
		start = time.Unix(0, 0)
	}
	return &FakeClock{now: start}
}

func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *FakeClock) NowNanos() int64 {
	return c.Now().UnixNano()
}

// Advance moves the virtual clock forward. Negative advances are allowed for
// tests that explicitly exercise clock movement, but production callers use
// non-decreasing clocks.
func (c *FakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
}

// Set replaces the virtual time.
func (c *FakeClock) Set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = t
}
