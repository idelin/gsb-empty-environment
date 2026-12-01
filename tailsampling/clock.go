package tailsampling

import (
	"sync"
	"time"
)

// Clock is the time source used by the engine, the token bucket and the
// decision cache. Inject FakeClock in tests to make waiting windows and rate
// refill deterministic without sleeping.
type Clock interface {
	Now() time.Time
}

// RealClock returns wall-clock time and is the production default.
type RealClock struct{}

// Now implements Clock.
func (RealClock) Now() time.Time { return time.Now() }

// FakeClock is a mutex-protected manual clock for deterministic virtual-time
// tests. It is safe for concurrent use.
type FakeClock struct {
	mu sync.Mutex
	t  time.Time
}

// NewFakeClock creates a FakeClock pinned at t.
func NewFakeClock(t time.Time) *FakeClock { return &FakeClock{t: t} }

// Now returns the current virtual time.
func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

// Set moves the clock to t.
func (c *FakeClock) Set(t time.Time) {
	c.mu.Lock()
	c.t = t
	c.mu.Unlock()
}

// Advance moves the clock forward by d and returns the resulting time.
func (c *FakeClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	c.t = c.t.Add(d)
	now := c.t
	c.mu.Unlock()
	return now
}
