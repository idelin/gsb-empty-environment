// Package qos provides embeddable, allocation-free traffic metering and
// three-color marking primitives for gateway data planes.
//
// It implements:
//
//   - GCRA: a pure-integer, nanosecond Generic Cell Rate Algorithm (virtual
//     scheduling / theoretical arrival time variant) with zero timer overhead.
//   - srTCM: the IETF RFC 2697 single-rate three-color marker.
//   - trTCM: the IETF RFC 2698 two-rate three-color marker.
//
// All state is kept in integer units (nanoseconds and integer tokens); no
// floating-point arithmetic is ever accumulated, so long-running meters do not
// drift. Every operation takes the current time as an explicit nanosecond
// argument, which makes the algorithms deterministic and trivially testable
// with injected offline clocks.
package qos

// Color is the packet color assigned by a three-color marker, per RFC 2697
// section 4 and RFC 2698 section 4.
type Color uint8

const (
	// Green means the packet is conforming to the committed rate/burst.
	Green Color = iota
	// Yellow means the packet exceeds the committed profile but stays within
	// the excess (srTCM) or peak (trTCM) profile.
	Yellow
	// Red means the packet is non-conforming and may be dropped.
	Red
)

// String renders the color using the conventional capitalized names.
func (c Color) String() string {
	switch c {
	case Green:
		return "Green"
	case Yellow:
		return "Yellow"
	case Red:
		return "Red"
	default:
		return "Color(unknown)"
	}
}

// Mode selects whether a marker ignores or honors the incoming packet color.
type Mode uint8

const (
	// ColorBlind mode ignores the color (if any) carried by the incoming
	// packet and marks every packet solely from bucket state.
	ColorBlind Mode = iota
	// ColorAware mode never promotes a pre-colored packet: an incoming Red
	// stays Red, and an incoming Yellow can at best stay Yellow.
	ColorAware
)

// Marker is the common interface of the three-color markers.
type Marker interface {
	// Mark colors a packet of the given size (in tokens/bytes) at time nowNs.
	// In ColorAware mode incoming is the packet's pre-assigned color; it is
	// ignored in ColorBlind mode.
	Mark(nowNs int64, size int64, incoming Color) Color
	// Reset restores the marker to its full-burst initial state at time nowNs.
	Reset(nowNs int64)
}
