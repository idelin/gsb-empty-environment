package http2

import "fmt"

// ErrorScope distinguishes errors that terminate a connection from errors
// that reset one stream.
type ErrorScope uint8

const (
	// ScopeConnection means the error is a connection error (RFC 9113
	// Section 5.4.1). The connection must be closed.
	ScopeConnection ErrorScope = iota + 1
	// ScopeStream means the error is a stream error (RFC 9113 Section
	// 5.4.2). Only StreamID is reset.
	ScopeStream
)

func (s ErrorScope) String() string {
	switch s {
	case ScopeConnection:
		return "connection"
	case ScopeStream:
		return "stream"
	default:
		return fmt.Sprintf("ErrorScope(%d)", uint8(s))
	}
}

// Error is a typed HTTP/2 protocol error. Code and Scope identify the wire
// error; StreamID is zero for connection errors.
type Error struct {
	Scope    ErrorScope
	Code     ErrorCode
	StreamID uint32
	Reason   string
}

func (e *Error) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Scope == ScopeStream {
		return fmt.Sprintf("http2: stream %d: %s: %s", e.StreamID, e.Code, e.Reason)
	}
	return fmt.Sprintf("http2: connection: %s: %s", e.Code, e.Reason)
}

// IsConnection reports whether e is a connection error.
func (e *Error) IsConnection() bool {
	return e != nil && e.Scope == ScopeConnection
}

// IsStream reports whether e is a stream error.
func (e *Error) IsStream() bool {
	return e != nil && e.Scope == ScopeStream
}

// ErrorScope returns the scope of e.
func (e *Error) ErrorScope() ErrorScope {
	if e == nil {
		return 0
	}
	return e.Scope
}

// ErrorCode returns the RFC 9113 error code of e.
func (e *Error) ErrorCode() ErrorCode {
	if e == nil {
		return ErrCodeNoError
	}
	return e.Code
}

// ErrorStreamID returns the affected stream identifier, or zero for a
// connection error.
func (e *Error) ErrorStreamID() uint32 {
	if e == nil {
		return 0
	}
	return e.StreamID
}

// NewConnectionError constructs a connection-level protocol error.
func NewConnectionError(code ErrorCode, format string, args ...any) *Error {
	return &Error{Scope: ScopeConnection, Code: code, Reason: fmt.Sprintf(format, args...)}
}

// NewStreamError constructs a stream-level protocol error.
func NewStreamError(streamID uint32, code ErrorCode, format string, args ...any) *Error {
	return &Error{
		Scope:    ScopeStream,
		Code:     code,
		StreamID: streamID,
		Reason:   fmt.Sprintf(format, args...),
	}
}

// AsError extracts an *Error from err.
func AsError(err error) (*Error, bool) {
	e, ok := err.(*Error)
	return e, ok
}

// IsConnectionError reports whether err is an *Error with connection scope.
func IsConnectionError(err error) bool {
	e, ok := AsError(err)
	return ok && e.IsConnection()
}

// IsStreamError reports whether err is an *Error with stream scope.
func IsStreamError(err error) bool {
	e, ok := AsError(err)
	return ok && e.IsStream()
}

// ErrorCodeOf extracts the HTTP/2 error code from err.
func ErrorCodeOf(err error) (ErrorCode, bool) {
	e, ok := AsError(err)
	if !ok {
		return ErrCodeNoError, false
	}
	return e.Code, true
}
