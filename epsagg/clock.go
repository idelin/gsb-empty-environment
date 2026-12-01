package epsagg

import "time"

// Clock is the time source used by the engine. Inject a FakeClock in
// deterministic simulations; the default is time.Now.
type Clock interface {
	Now() time.Time
}

// SystemClock reads the wall clock.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time { return time.Now() }

// FakeClock is a mutable, deterministic Clock for simulation and tests.
// It is not safe for concurrent use.
type FakeClock struct {
	current time.Time
}

// NewFakeClock creates a FakeClock initialised at t.
func NewFakeClock(t time.Time) *FakeClock {
	return &FakeClock{current: t}
}

// Now returns the simulated current time.
func (c *FakeClock) Now() time.Time { return c.current }

// Set moves the clock to t.
func (c *FakeClock) Set(t time.Time) { c.current = t }

// Advance moves the clock forward by d.
func (c *FakeClock) Advance(d time.Duration) { c.current = c.current.Add(d) }
