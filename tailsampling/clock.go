package tailsampling

import "time"

// Clock abstracts time so tests and production deployments drive the engine
// deterministically. No background goroutine and no time.Sleep is required:
// callers advance a VirtualClock and invoke Processor.Tick explicitly.
type Clock interface {
	Now() time.Time
}

// VirtualClock is a manually advanced, deterministic clock.
type VirtualClock struct {
	now time.Time
}

// NewVirtualClock creates a clock anchored at start (use time.Unix for tests).
func NewVirtualClock(start time.Time) *VirtualClock {
	return &VirtualClock{now: start}
}

// Now returns the current virtual time.
func (c *VirtualClock) Now() time.Time {
	return c.now
}

// Advance moves the virtual clock forward. Negative durations are ignored.
func (c *VirtualClock) Advance(d time.Duration) time.Time {
	if d > 0 {
		c.now = c.now.Add(d)
	}
	return c.now
}

// Set jumps the clock to an explicit instant.
func (c *VirtualClock) Set(t time.Time) time.Time {
	c.now = t
	return c.now
}

// SystemClock delegates to the wall clock for non-test deployments.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time {
	return time.Now()
}
