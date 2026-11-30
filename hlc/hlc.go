// Package hlc implements a monotonic Hybrid Logical Clock as described in
// the HLC paper (Kulkarni et al., 2014).
//
// Every timestamp is the pair (WallTime, Logical). WallTime is a physical
// nanosecond clock reading; Logical is a Lamport-style counter that breaks
// ties when several events share the same physical reading. Timestamps are
// totally ordered by WallTime first and Logical second.
//
// The clock enforces a configurable maximum clock offset: a remote timestamp
// received over the network whose physical time leads the local physical
// clock by more than maxOffset is rejected and never advances local state,
// preventing a runaway peer clock from polluting the timestamp ordering.
package hlc

import (
	"errors"
	"fmt"
	"sync"
	"time"
)

// ErrClockOffsetExceeded is returned when a remote HLC timestamp leads the
// local physical clock by more than the configured maxOffset.
var ErrClockOffsetExceeded = errors.New("hlc: remote timestamp exceeds max clock offset")

// ErrLogicalOverflow is returned when the logical counter would overflow.
var ErrLogicalOverflow = errors.New("hlc: logical counter overflow")

// Timestamp is an HLC timestamp: a physical wall time in nanoseconds paired
// with a logical counter.
type Timestamp struct {
	WallTime int64
	Logical  int32
}

// Compare returns -1, 0 or 1 when t is respectively before, equal to or
// after other.
func (t Timestamp) Compare(other Timestamp) int {
	switch {
	case t.WallTime < other.WallTime:
		return -1
	case t.WallTime > other.WallTime:
		return 1
	case t.Logical < other.Logical:
		return -1
	case t.Logical > other.Logical:
		return 1
	default:
		return 0
	}
}

// Before reports whether t is strictly earlier than other.
func (t Timestamp) Before(other Timestamp) bool { return t.Compare(other) < 0 }

// After reports whether t is strictly later than other.
func (t Timestamp) After(other Timestamp) bool { return t.Compare(other) > 0 }

// Equal reports whether two timestamps are identical.
func (t Timestamp) Equal(other Timestamp) bool { return t.Compare(other) == 0 }

// AddWall returns a timestamp whose wall time is shifted by deltaNanos. The
// logical counter is preserved.
func (t Timestamp) AddWall(deltaNanos int64) Timestamp {
	return Timestamp{WallTime: t.WallTime + deltaNanos, Logical: t.Logical}
}

// String renders the timestamp as wallTime.logical.
func (t Timestamp) String() string {
	return fmt.Sprintf("%d.%d", t.WallTime, t.Logical)
}

// Max returns the larger of two timestamps under HLC ordering.
func Max(a, b Timestamp) Timestamp {
	if a.Compare(b) >= 0 {
		return a
	}
	return b
}

// Option configures a Clock at construction.
type Option func(*Clock)

// WithWallClock injects a physical clock source. This is mainly useful for
// deterministic tests; the default is time.Now.
func WithWallClock(fn func() time.Time) Option {
	return func(c *Clock) {
		if fn != nil {
			c.wall = fn
		}
	}
}

// Clock is a concurrency-safe hybrid logical clock.
type Clock struct {
	mu        sync.Mutex
	maxOffset int64 // nanoseconds
	wall      func() time.Time
	ts        Timestamp
}

// NewClock creates a clock that tolerates at most maxOffset of physical
// clock skew against peers.
func NewClock(maxOffset time.Duration, opts ...Option) *Clock {
	c := &Clock{
		maxOffset: int64(maxOffset),
		wall:      time.Now,
	}
	for _, opt := range opts {
		opt(c)
	}
	return c
}

// MaxOffset returns the configured maximum clock offset.
func (c *Clock) MaxOffset() time.Duration { return time.Duration(c.maxOffset) }

// Now stamps a local event. It implements the local-event HLC rule:
// if the physical clock moved past the last timestamp's wall time the
// logical counter resets to zero, otherwise the logical counter ticks.
func (c *Clock) Now() Timestamp {
	c.mu.Lock()
	defer c.mu.Unlock()

	pt := c.wall().UnixNano()
	if pt > c.ts.WallTime {
		c.ts = Timestamp{WallTime: pt}
	} else {
		c.ts.Logical++
	}
	return c.ts
}

// Observe applies the HLC receive rule to a timestamp carried by an inbound
// message and returns the resulting local timestamp.
//
// The remote timestamp is rejected (without mutating clock state) when its
// wall time leads the local physical clock by more than maxOffset. On
// acceptance the new wall time is the maximum of the local physical time,
// the local HLC wall time and the remote wall time, and the logical counter
// follows the standard HLC merge rules.
func (c *Clock) Observe(remote Timestamp) (Timestamp, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	pt := c.wall().UnixNano()
	if remote.WallTime > pt+c.maxOffset {
		return c.ts, fmt.Errorf("%w: remote wall %d leads local wall %d beyond %d ns",
			ErrClockOffsetExceeded, remote.WallTime, pt, c.maxOffset)
	}

	local := c.ts
	newWall := pt
	if local.WallTime > newWall {
		newWall = local.WallTime
	}
	if remote.WallTime > newWall {
		newWall = remote.WallTime
	}

	var newLogical int32
	switch {
	case newWall == local.WallTime && newWall == remote.WallTime:
		newLogical = maxInt32(local.Logical, remote.Logical) + 1
	case newWall == local.WallTime:
		newLogical = local.Logical + 1
	case newWall == remote.WallTime:
		newLogical = remote.Logical + 1
	default:
		newLogical = 0
	}
	if newLogical < 0 {
		return c.ts, ErrLogicalOverflow
	}

	c.ts = Timestamp{WallTime: newWall, Logical: newLogical}
	return c.ts, nil
}

// Peek returns a copy of the current timestamp without advancing it.
func (c *Clock) Peek() Timestamp {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.ts
}

func maxInt32(a, b int32) int32 {
	if a > b {
		return a
	}
	return b
}
