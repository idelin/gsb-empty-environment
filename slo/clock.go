// Package slo implements a zero-dependency Multi-Window Multi-Burn-Rate
// (MWMB) SLO evaluation and alert suppression engine for observability
// platforms.
//
// The package is organized around four layers:
//
//   - Store: minute-aligned ring buckets aggregating Good/Total event
//     counts, with grace-period merging of late (out-of-order) points and
//     explicit drop accounting.
//   - EvaluateWindow / EvaluateRule: exact rolling-window error-rate and
//     burn-rate computation with denominator protection and dual-window
//     (long + short) threshold + minEvents gating.
//   - Engine: alert lifecycle (Pending debounce, Firing, Resolved hold),
//     severity-based suppression and SilenceMatcher evaluation.
//   - Router: label-matched routes with group-by aggregation into
//     RouteGroup batches.
//
// Every time source is injected through Clock, so the whole pipeline can
// be driven by a VirtualClock in deterministic boundary simulations.
package slo

import (
	"sync"
	"time"
)

// Clock is the injectable time source used by every component in the
// package. Production code may use SystemClock; tests and simulations use
// VirtualClock.
type Clock interface {
	Now() time.Time
}

// SystemClock reads the real wall clock. It is the production Clock
// implementation; the package itself never calls time.Now directly.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time { return time.Now() }

// VirtualClock is a deterministic Clock whose time only advances when the
// caller explicitly calls Advance or Set. It is safe for concurrent use.
type VirtualClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewVirtualClock creates a VirtualClock initialized at start.
func NewVirtualClock(start time.Time) *VirtualClock {
	return &VirtualClock{now: start}
}

// Now returns the virtual current time.
func (c *VirtualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Advance moves the clock forward by d and returns the resulting time.
// Negative durations move the clock backwards (primarily for tests).
func (c *VirtualClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
	return c.now
}

// Set assigns the clock time directly and returns it.
func (c *VirtualClock) Set(t time.Time) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = t
	return c.now
}
