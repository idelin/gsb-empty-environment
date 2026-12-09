package pgstream

import (
	"errors"
	"fmt"
)

// Code is the stable machine-readable category of a parse failure.
type Code string

const (
	CodeInvalidLength     Code = "invalid_message_length"
	CodeColumnCount       Code = "column_count_out_of_range"
	CodeMissingTerminator Code = "missing_string_terminator"
	CodeUnknownProtocol   Code = "unknown_protocol_version"
	CodeCopyTransition    Code = "invalid_copy_transition"
	CodeTruncated         Code = "truncated_stream"
	CodeInvalidMessage    Code = "invalid_protocol_message"
	CodeHandler           Code = "handler_error"
)

// Sentinel errors allow callers to use errors.Is while ParseError carries
// the precise stream offset.
var (
	ErrInvalidLength     = errors.New("invalid PostgreSQL message length")
	ErrColumnCount       = errors.New("column count is out of range")
	ErrMissingTerminator = errors.New("NUL string terminator is missing")
	ErrUnknownProtocol   = errors.New("unknown PostgreSQL protocol version or initial request code")
	ErrCopyTransition    = errors.New("invalid copy protocol state transition")
	ErrTruncated         = errors.New("PostgreSQL stream is truncated")
	ErrInvalidMessage    = errors.New("invalid PostgreSQL protocol message")
)

// ParseError describes the first protocol violation in an input stream.
// Offset is zero-based and counts bytes from the beginning of the stream
// passed to one Parser.
type ParseError struct {
	Code   Code
	Cause  error
	Offset int64
	Detail string
}

func (e *ParseError) Error() string {
	if e.Detail == "" {
		return fmt.Sprintf("pgstream: %s at offset %d: %v", e.Code, e.Offset, e.Cause)
	}
	return fmt.Sprintf("pgstream: %s at offset %d: %s (%v)", e.Code, e.Offset, e.Detail, e.Cause)
}

// Unwrap exposes the matching sentinel error.
func (e *ParseError) Unwrap() error { return e.Cause }

// AsParseError returns the *ParseError contained in err, if any.
func AsParseError(err error) (*ParseError, bool) {
	var parseErr *ParseError
	if errors.As(err, &parseErr) {
		return parseErr, true
	}
	return nil, false
}

func protocolError(code Code, cause error, offset int64, format string, args ...any) *ParseError {
	return &ParseError{
		Code:   code,
		Cause:  cause,
		Offset: offset,
		Detail: fmt.Sprintf(format, args...),
	}
}
