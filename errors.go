package h2flow

import (
	"errors"
	"fmt"
)

// Sentinel errors returned by this package.
var (
	ErrFlowControl        = errors.New("h2flow: flow-control error")
	ErrProtocol           = errors.New("h2flow: protocol error")
	ErrBlocked            = errors.New("h2flow: flow-control window blocked")
	ErrUnknownStream      = errors.New("h2flow: unknown stream")
	ErrStreamClosed       = errors.New("h2flow: stream closed")
	ErrStreamExists       = errors.New("h2flow: stream already exists")
	ErrTooManyStreams     = errors.New("h2flow: maximum concurrent streams exceeded")
	ErrSchedulerClosed    = errors.New("h2flow: scheduler closed")
	ErrConsumeExceedsData = errors.New("h2flow: consume exceeds received bytes")
	ErrFrameTooLarge      = errors.New("h2flow: frame exceeds maximum frame size")
	ErrInvalidArgument    = errors.New("h2flow: invalid argument")
)

// FlowControlLevel identifies the scope of a flow-control error.
type FlowControlLevel uint8

const (
	// LevelConnection means that the connection-level window is affected.
	LevelConnection FlowControlLevel = iota
	// LevelStream means that a single stream's window is affected.
	LevelStream
)

func (l FlowControlLevel) String() string {
	if l == LevelConnection {
		return "connection"
	}
	return "stream"
}

// FlowControlError reports an HTTP/2 flow-control violation. For a connection
// level error StreamID is zero. For a stream-level error it is the affected
// stream.
type FlowControlError struct {
	Level    FlowControlLevel
	StreamID uint32
	Code     ErrorCode
	Window   int64
	Limit    int64
	Detail   string
}

func (e *FlowControlError) Error() string {
	if e.Detail != "" {
		return fmt.Sprintf("h2flow: %s flow-control error (code %d, stream %d, window %d, limit %d): %s",
			e.Level, e.Code, e.StreamID, e.Window, e.Limit, e.Detail)
	}
	return fmt.Sprintf("h2flow: %s flow-control error (code %d, stream %d, window %d, limit %d)",
		e.Level, e.Code, e.StreamID, e.Window, e.Limit)
}

// Is makes errors.Is(err, ErrFlowControl) work for all flow-control errors.
func (e *FlowControlError) Is(target error) bool {
	return target == ErrFlowControl
}

// ProtocolError reports a non-flow-control HTTP/2 protocol violation. The
// scheduler and flow controllers use it for issues such as a zero
// WINDOW_UPDATE increment.
type ProtocolError struct {
	Level    FlowControlLevel
	StreamID uint32
	Code     ErrorCode
	Detail   string
}

func (e *ProtocolError) Error() string {
	if e.Detail != "" {
		return fmt.Sprintf("h2flow: %s protocol error (code %d, stream %d): %s",
			e.Level, e.Code, e.StreamID, e.Detail)
	}
	return fmt.Sprintf("h2flow: %s protocol error (code %d, stream %d)",
		e.Level, e.Code, e.StreamID)
}

// Is makes errors.Is(err, ErrProtocol) work for all protocol errors.
func (e *ProtocolError) Is(target error) bool {
	return target == ErrProtocol
}

// BlockedError means that a DATA frame cannot be sent yet. It is not a
// protocol violation: the caller should wait for WINDOW_UPDATE or a SETTINGS
// change.
type BlockedError struct {
	StreamID         uint32
	ConnectionWindow int64
	StreamWindow     int64
	MaxFrameSize     uint32
	Requested        int
}

func (e *BlockedError) Error() string {
	return fmt.Sprintf("h2flow: stream %d blocked (connection window %d, stream window %d, max frame %d, requested %d)",
		e.StreamID, e.ConnectionWindow, e.StreamWindow, e.MaxFrameSize, e.Requested)
}

// Is makes errors.Is(err, ErrBlocked) work for all blocked errors.
func (e *BlockedError) Is(target error) bool {
	return target == ErrBlocked
}

// Available returns the maximum number of DATA bytes that could be sent under
// the snapshot captured by the error.
func (e *BlockedError) Available() int {
	limit := int64(e.MaxFrameSize)
	if e.ConnectionWindow < limit {
		limit = e.ConnectionWindow
	}
	if e.StreamWindow < limit {
		limit = e.StreamWindow
	}
	if limit <= 0 {
		return 0
	}
	return int(limit)
}

// TooManyStreamsError reports a MAX_CONCURRENT_STREAMS admission failure.
type TooManyStreamsError struct {
	StreamID uint32
	Limit    uint32
}

func (e *TooManyStreamsError) Error() string {
	return fmt.Sprintf("h2flow: cannot open stream %d: %d concurrent streams are already active",
		e.StreamID, e.Limit)
}

func (e *TooManyStreamsError) Is(target error) bool {
	return target == ErrTooManyStreams
}
