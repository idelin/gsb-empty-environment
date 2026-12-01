// Package pool implements a dependency-free, deterministic instance pool and
// autoscaling controller for a multi-tenant serverless function platform.
//
// The controller owns per-function instance fleets, routes concurrent
// requests to the least-loaded non-full Active instance, borrows pre-warmed
// instances from a Warm Pool, coalesces burst requests onto in-flight cold
// starts, and performs debounced scale-down with graceful Draining.
//
// All time observations go through the injected Clock, so the whole
// controller can be driven deterministically with a FakeClock in tests.
// Callers drive time by invoking Manager.Tick on their own schedule (for
// example a time.Ticker backed by SystemClock in production).
package pool

import "time"

// Clock is the single source of time used by the controller.
type Clock interface {
	Now() time.Time
}

// SystemClock returns the wall-clock time.
type SystemClock struct{}

// Now implements Clock.
func (SystemClock) Now() time.Time { return time.Now() }

// FakeClock is a manually controlled Clock for deterministic simulations and
// tests. It is safe to use from a single goroutine (the controller serializes
// access through its Manager mutex).
type FakeClock struct {
	now time.Time
}

// NewFakeClock creates a FakeClock initialized to start.
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{now: start}
}

// Now implements Clock.
func (c *FakeClock) Now() time.Time { return c.now }

// Set moves the clock to t.
func (c *FakeClock) Set(t time.Time) { c.now = t }

// Advance moves the clock forward by d and returns the resulting time.
func (c *FakeClock) Advance(d time.Duration) time.Time {
	c.now = c.now.Add(d)
	return c.now
}
