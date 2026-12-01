// Package clock defines an explicit, injectable time source so that the QUIC
// loss detector and the BBRv2 controller can be driven by a monotonic,
// controllable clock. This makes every algorithm deterministic and testable
// without ever touching the wall clock.
package clock

import "time"

// Time is an instant measured in nanoseconds on an arbitrary monotonic
// timeline. The absolute value has no meaning; only differences between two
// Time values produced by the same Clock are meaningful.
type Time int64

// Duration is a signed interval in nanoseconds.
type Duration int64

// Sub returns the elapsed time t-u.
func (t Time) Sub(u Time) Duration { return Duration(t - u) }

// Add returns t+d.
func (t Time) Add(d Duration) Time { return t + Time(d) }

// Before reports whether t is earlier than u.
func (t Time) Before(u Time) bool { return t < u }

// After reports whether t is later than u.
func (t Time) After(u Time) bool { return t > u }

// StandardDuration converts to a time.Duration for convenience (logging, etc.).
func (d Duration) StandardDuration() time.Duration { return time.Duration(d) }

// FromStandard converts a time.Duration to this package's Duration.
func FromStandard(d time.Duration) Duration { return Duration(d) }

// Clock is the minimal time interface consumed by the stack.
type Clock interface {
	// Now returns the current time on the clock's monotonic timeline.
	Now() Time
}

// ManualClock is a deterministic Clock whose time only advances when the
// caller explicitly moves it. It is safe to use as the single time source for
// an entire simulated connection.
type ManualClock struct {
	t Time
}

// NewManualClock returns a ManualClock anchored at time zero.
func NewManualClock() *ManualClock { return &ManualClock{} }

// At returns a ManualClock initialized to t.
func At(t Time) *ManualClock { return &ManualClock{t: t} }

// Now implements Clock.
func (c *ManualClock) Now() Time { return c.t }

// Advance moves the clock forward by d (negative values are rejected).
func (c *ManualClock) Advance(d Duration) {
	if d > 0 {
		c.t += Time(d)
	}
}

// Set moves the clock to an absolute instant; the instant must not be in the
// past so that the timeline stays monotonic.
func (c *ManualClock) Set(t Time) {
	if t >= c.t {
		c.t = t
	}
}

// Milliseconds is a small helper for constructing durations in tests.
func Milliseconds(n int64) Duration { return Duration(n) * 1_000_000 }

// Microseconds is a small helper for constructing durations in tests.
func Microseconds(n int64) Duration { return Duration(n) * 1_000 }

// Seconds is a small helper for constructing durations in tests.
func Seconds(n int64) Duration { return Duration(n) * 1_000_000_000 }
