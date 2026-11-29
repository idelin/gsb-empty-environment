package amqpsec

import "fmt"

// ViolationKind classifies a protocol violation so the embedding proxy can
// decide how to log and report a blocked connection.
type ViolationKind int

const (
	// KindProtocol covers malformed protocol headers, unknown frame
	// types, bad frame-end octets and structurally invalid frames.
	KindProtocol ViolationKind = iota + 1
	// KindFrameMax covers frames exceeding the negotiated frame-max.
	KindFrameMax
	// KindChannel covers frames on unopened, closed, closing or
	// out-of-range channels, and channel-scope violations such as
	// content frames on channel 0 or heartbeats on non-zero channels.
	KindChannel
	// KindSmuggling covers frame-smuggling attempts: content body bytes
	// exceeding the declared body-size, or method/header frames
	// injected before the declared body has been fully received.
	KindSmuggling
)

func (k ViolationKind) String() string {
	switch k {
	case KindProtocol:
		return "protocol"
	case KindFrameMax:
		return "frame-max"
	case KindChannel:
		return "channel"
	case KindSmuggling:
		return "smuggling"
	}
	return "unknown"
}

// ViolationError is a fatal protocol violation. Any ViolationError
// returned by this package means the connection must be blocked
// immediately; the Connection latches the error and refuses further input.
type ViolationError struct {
	Kind    ViolationKind
	Channel uint16
	Msg     string
}

func (e *ViolationError) Error() string {
	return fmt.Sprintf("amqpsec: %s violation on channel %d: %s", e.Kind, e.Channel, e.Msg)
}
