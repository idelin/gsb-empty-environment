package cassandra

import "time"

// Clock abstracts time so hint windows and hedge delays are deterministic in
// tests. RealClock uses the wall clock; tests can advance a FakeClock.
type Clock interface {
	Now() time.Time
	Sleep(d time.Duration)
}

// RealClock delegates to the standard time package.
type RealClock struct{}

// Now returns the current wall-clock time.
func (RealClock) Now() time.Time { return time.Now() }

// Sleep blocks for d.
func (RealClock) Sleep(d time.Duration) { time.Sleep(d) }

// FakeClock is a manually advanced clock. Sleep is simulated by advancing
// the logical time and never blocks the goroutine.
type FakeClock struct {
	now time.Time
}

// NewFakeClock starts the clock at start.
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{now: start}
}

// Now returns the logical time.
func (c *FakeClock) Now() time.Time { return c.now }

// Sleep advances the logical clock by d.
func (c *FakeClock) Sleep(d time.Duration) { c.now = c.now.Add(d) }

// Advance moves the logical clock forward by d.
func (c *FakeClock) Advance(d time.Duration) { c.now = c.now.Add(d) }
