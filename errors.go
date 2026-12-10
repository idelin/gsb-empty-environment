package syslog

import (
	"errors"
	"fmt"
)

// ErrorCode identifies the first protocol violation detected by the decoder.
type ErrorCode string

const (
	CodeInvalidFraming         ErrorCode = "invalid_framing"
	CodeInvalidFrameLength     ErrorCode = "invalid_frame_length"
	CodeFrameTooLarge          ErrorCode = "frame_too_large"
	CodeInvalidMessage         ErrorCode = "invalid_message"
	CodeInvalidStructuredData  ErrorCode = "invalid_structured_data"
	CodeUnclosedStructuredData ErrorCode = "unclosed_structured_data"
	CodeInvalidEscape          ErrorCode = "invalid_escape"
	CodeTruncatedStream        ErrorCode = "truncated_stream"
)

// Sentinel errors allow callers to classify failures with errors.Is.
var (
	ErrInvalidFraming         = errors.New("syslog: invalid frame boundary")
	ErrInvalidFrameLength     = errors.New("syslog: invalid octet-counting frame length")
	ErrFrameTooLarge          = errors.New("syslog: frame exceeds maximum message size")
	ErrInvalidMessage         = errors.New("syslog: invalid RFC 5424 message")
	ErrInvalidStructuredData  = errors.New("syslog: invalid structured-data syntax")
	ErrUnclosedStructuredData = errors.New("syslog: unclosed structured-data bracket")
	ErrInvalidEscape          = errors.New("syslog: invalid structured-data escape")
	ErrTruncatedStream        = errors.New("syslog: incomplete syslog frame")
	ErrDecoderClosed          = errors.New("syslog: decoder is closed")
)

// ParseError describes a protocol violation. Offset is the zero-based byte
// offset in the complete concatenated input stream, independent of chunking.
type ParseError struct {
	Offset      int64
	FrameOffset int64
	Code        ErrorCode
	Byte        byte
	Reason      string
	Err         error
}

func (e *ParseError) Error() string {
	reason := e.Reason
	if reason == "" && e.Err != nil {
		reason = e.Err.Error()
	}
	return fmt.Sprintf("syslog: %s at byte offset %d: %s", e.Code, e.Offset, reason)
}

func (e *ParseError) Unwrap() error {
	return e.Err
}
