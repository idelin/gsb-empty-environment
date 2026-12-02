// Package hlc implements a Hybrid Logical Clock (HLC) as described in the
// paper "Logical Physical Clocks" (Kulkarni et al., 2014).
//
// Every timestamp is a pair (WallTime, Logical) and forms a strict total
// order: WallTime is compared first and Logical breaks ties. Each node owns a
// Clock whose WallTime component is bounded by the configured maximum clock
// offset (maxOffset): merging a remote timestamp whose physical component is
// more than maxOffset ahead of the local physical clock fails immediately with
// ErrMaxOffsetExceeded and leaves the clock state untouched.
//
// The package only depends on the Go standard library.
package hlc

import (
	"errors"
	"fmt"
	"sync"
	"time"
)

// ErrMaxOffsetExceeded is returned when a remote timestamp cannot be merged
// because its physical component is more than the configured maxOffset ahead
// of the local physical clock.
var ErrMaxOffsetExceeded = errors.New("hlc: remote timestamp exceeds maximum clock offset")

// Timestamp is an HLC timestamp: a physical wall-time component in nanoseconds
// and a logical component that totally orders events sharing the same
// WallTime.
type Timestamp struct {
	WallTime int64
	Logical  int32
}

// Zero is the zero value of Timestamp, which precedes every timestamp issued
// by a Clock.
var Zero = Timestamp{}

// Compare imposes a strict total order on timestamps. It returns -1 when t
// precedes other, 0 when they are equal and +1 when t follows other.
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

// Equal reports whether t and other are the same point in the total order.
func (t Timestamp) Equal(other Timestamp) bool { return t.Compare(other) == 0 }

// Before reports whether t strictly precedes other.
func (t Timestamp) Before(other Timestamp) bool { return t.Compare(other) < 0 }

// After reports whether t strictly follows other.
func (t Timestamp) After(other Timestamp) bool { return t.Compare(other) > 0 }

// LessEq reports whether t precedes or equals other.
func (t Timestamp) LessEq(other Timestamp) bool { return t.Compare(other) <= 0 }

// Next returns the timestamp immediately following t in the total order,
// keeping the same physical component and bumping the logical component.
func (t Timestamp) Next() Timestamp {
	return Timestamp{WallTime: t.WallTime, Logical: t.Logical + 1}
}

// Add returns a timestamp whose physical component is t.WallTime plus nanos.
// The logical component is reset because the result denotes a pure physical
// time bound (for example an uncertainty window edge).
func (t Timestamp) Add(nanos int64) Timestamp {
	return Timestamp{WallTime: t.WallTime + nanos, Logical: 0}
}

// IsZero reports whether t is the zero timestamp.
func (t Timestamp) IsZero() bool { return t.WallTime == 0 && t.Logical == 0 }

// String renders the timestamp as "<wall>,<logical>".
func (t Timestamp) String() string {
	return fmt.Sprintf("%d,%d", t.WallTime, t.Logical)
}

// Manual is a controllable physical time source, mainly useful for
// deterministic tests that need to inject clock skew.
type Manual struct {
	mu  sync.Mutex
	now int64
}

// NewManual creates a manual clock anchored at the given time.
func NewManual(initial time.Time) *Manual {
	return &Manual{now: initial.UnixNano()}
}

// Now returns the current physical time in nanoseconds.
func (m *Manual) Now() int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.now
}

// Set moves the physical clock to the given nanosecond instant.
func (m *Manual) Set(nanos int64) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.now = nanos
}

// Advance moves the physical clock forward by d and returns the new instant.
func (m *Manual) Advance(d time.Duration) int64 {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.now += int64(d)
	return m.now
}

// Clock is a node-local hybrid logical clock. It is safe for concurrent use.
type Clock struct {
	mu        sync.Mutex
	physical  func() int64
	maxOffset int64
	last      Timestamp
}

// NewClock builds a clock backed by the given physical time source and bounded
// by maxOffset.
func NewClock(physical func() int64, maxOffset time.Duration) *Clock {
	if physical == nil {
		physical = time.Now().UnixNano
	}
	return &Clock{
		physical:  physical,
		maxOffset: int64(maxOffset),
	}
}

// MaxOffset returns the configured maximum clock offset.
func (c *Clock) MaxOffset() time.Duration {
	return time.Duration(c.maxOffset)
}

// maxOffsetNanos returns the offset bound in nanoseconds.
func (c *Clock) maxOffsetNanos() int64 { return c.maxOffset }

// PhysicalNow returns the underlying physical time in nanoseconds.
func (c *Clock) PhysicalNow() int64 { return c.physical() }

// MaxPhysical returns the largest physical timestamp this node is willing to
// accept from a remote node without declaring excessive clock skew.
func (c *Clock) MaxPhysical() int64 {
	return c.physical() + c.maxOffset
}

// Last returns the most recently issued HLC timestamp without advancing the
// clock.
func (c *Clock) Last() Timestamp {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.last
}

// Now advances the clock for a local event and returns the resulting
// timestamp:
//
//   - when physical time moved past the last HLC timestamp, the logical
//     component resets to zero;
//   - otherwise the logical component is incremented while WallTime is kept.
func (c *Clock) Now() Timestamp {
	c.mu.Lock()
	defer c.mu.Unlock()

	physical := c.physical()
	if physical > c.last.WallTime {
		c.last = Timestamp{WallTime: physical}
	} else {
		c.last = Timestamp{WallTime: c.last.WallTime, Logical: c.last.Logical + 1}
	}
	return c.last
}

// Update merges a timestamp received from a remote node into the local clock
// and returns the new local timestamp.
//
// If the remote physical component is more than maxOffset ahead of the local
// physical clock, ErrMaxOffsetExceeded is returned immediately and the local
// clock is left unchanged. Otherwise the standard HLC merge rule is applied:
// the largest physical component wins and the logical component is derived
// from whichever input(s) share that physical component, incremented by one.
func (c *Clock) Update(remote Timestamp) (Timestamp, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	physical := c.physical()
	if remote.WallTime > physical+c.maxOffset {
		return Zero, fmt.Errorf("%w: remote physical %d > local physical %d + maxOffset %d",
			ErrMaxOffsetExceeded, remote.WallTime, physical, c.maxOffset)
	}

	nextPhysical := physical
	if c.last.WallTime > nextPhysical {
		nextPhysical = c.last.WallTime
	}
	if remote.WallTime > nextPhysical {
		nextPhysical = remote.WallTime
	}

	var nextLogical int32
	switch {
	case nextPhysical == c.last.WallTime && nextPhysical == remote.WallTime:
		nextLogical = c.last.Logical
		if remote.Logical > nextLogical {
			nextLogical = remote.Logical
		}
		nextLogical++
	case nextPhysical == c.last.WallTime:
		nextLogical = c.last.Logical + 1
	case nextPhysical == remote.WallTime:
		nextLogical = remote.Logical + 1
	default:
		nextLogical = 0
	}

	c.last = Timestamp{WallTime: nextPhysical, Logical: nextLogical}
	return c.last, nil
}
