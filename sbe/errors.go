package sbe

import (
	"errors"
	"fmt"
)

// Category identifies the class of a stream or schema violation.
type Category string

const (
	// ErrTruncated means the stream ended before a required byte range was read.
	ErrTruncated Category = "truncated"
	// ErrUnknownTemplate means the frame template id has no schema message.
	ErrUnknownTemplate Category = "unknown_template"
	// ErrUnknownSchema means the frame schema id has no registered schema.
	ErrUnknownSchema Category = "unknown_schema"
	// ErrBlockTooSmall means a declared fixed block is shorter than its base layout.
	ErrBlockTooSmall Category = "block_too_small"
	// ErrGroupCountOutOfRange means a group count exceeds the configured safety bound.
	ErrGroupCountOutOfRange Category = "group_count_out_of_range"
	// ErrDepthLimit means nested groups exceed the configured maximum depth.
	ErrDepthLimit Category = "depth_limit"
	// ErrInvalidLength means a length prefix or declared size is outside the allowed range.
	ErrInvalidLength Category = "invalid_length"
	// ErrIO means an underlying reader returned a non-EOF I/O error.
	ErrIO Category = "io_error"
	// ErrSchema means a schema definition is invalid.
	ErrSchema Category = "schema_invalid"
)

// ParseError carries the absolute stream offset of the first violating byte.
type ParseError struct {
	Category Category
	Offset   int64
	Path     string
	Message  string
	cause    error
}

func (e *ParseError) Error() string {
	if e.Path != "" {
		return fmt.Sprintf("sbe: %s at offset %d (%s): %s", e.Category, e.Offset, e.Path, e.Message)
	}
	return fmt.Sprintf("sbe: %s at offset %d: %s", e.Category, e.Offset, e.Message)
}

// Unwrap exposes the underlying I/O error when present.
func (e *ParseError) Unwrap() error { return e.cause }

func newParseError(category Category, offset int64, format string, args ...any) *ParseError {
	return &ParseError{Category: category, Offset: offset, Message: fmt.Sprintf(format, args...)}
}

func newParseErrorWrap(category Category, offset int64, cause error, format string, args ...any) *ParseError {
	return &ParseError{Category: category, Offset: offset, Message: fmt.Sprintf(format, args...), cause: cause}
}

// AsParseError returns the first *ParseError in err's chain.
func AsParseError(err error) (*ParseError, bool) {
	var parseErr *ParseError
	if errors.As(err, &parseErr) {
		return parseErr, true
	}
	return nil, false
}
