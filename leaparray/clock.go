package leaparray

import (
	"sync/atomic"
	"time"
)

// Clock abstracts time acquisition so that window behavior can be driven
// deterministically in tests.
type Clock interface {
	Now() time.Time
}

// SystemClock reads the wall clock via time.Now.
type SystemClock struct{}

// Now implements Clock.
func (SystemClock) Now() time.Time { return time.Now() }

// FakeClock is a concurrency-safe, manually controllable Clock used in tests.
// Its instant is stored as a single atomic nanosecond value, so concurrent
// Now/Advance callers never trigger a data race.
type FakeClock struct {
	nano atomic.Int64
}

// NewFakeClock creates a FakeClock positioned at start.
func NewFakeClock(start time.Time) *FakeClock {
	c := &FakeClock{}
	c.nano.Store(start.UnixNano())
	return c
}

// Now implements Clock.
func (c *FakeClock) Now() time.Time { return time.Unix(0, c.nano.Load()) }

// Advance moves the clock forward by d (negative values move it backwards).
func (c *FakeClock) Advance(d time.Duration) { c.nano.Add(int64(d)) }

// Set jumps the clock to an absolute instant.
func (c *FakeClock) Set(t time.Time) { c.nano.Store(t.UnixNano()) }
