package jsonstream

import (
	"errors"
	"fmt"
)

// ErrClosed is returned by Feed after Close has completed successfully.
var ErrClosed = errors.New("jsonstream: extractor is closed")

// ParseError describes a byte-accurate JSON stream error. Offset is the
// zero-based byte offset in the complete logical input stream. Line and Column
// are one-based coordinates counted in bytes (multi-byte UTF-8 counts as
// multiple columns).
type ParseError struct {
	Offset int64
	Line   int
	Column int
	Reason string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf(
		"jsonstream: parse error at byte %d (line %d, column %d): %s",
		e.Offset, e.Line, e.Column, e.Reason,
	)
}

// AsParseError reports whether err is a *ParseError.
func AsParseError(err error) (*ParseError, bool) {
	var parseErr *ParseError
	if errors.As(err, &parseErr) {
		return parseErr, true
	}
	return nil, false
}
