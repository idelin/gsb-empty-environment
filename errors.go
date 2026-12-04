package nar

import (
	"errors"
	"fmt"
)

// Code identifies the class of NAR policy violation found by Validate.
type Code string

const (
	// CodeMagic means the stream does not begin with the "nix-archive-1" marker.
	CodeMagic Code = "bad-magic"
	// CodeSyntax means the fixed marker sequence or grammar was violated.
	CodeSyntax Code = "syntax"
	// CodeTruncated means the stream ended before a declared record was complete.
	CodeTruncated Code = "truncated"
	// CodeLengthOverflow means a little-endian 64-bit length cannot be safely
	// handled (it exceeds the platform int range or the configured cap).
	CodeLengthOverflow Code = "length-overflow"
	// CodePadding means an 8-byte alignment padding byte was non-zero.
	CodePadding Code = "bad-padding"
	// CodeTrailing means bytes remain after the single root node was consumed.
	CodeTrailing Code = "trailing-data"
	// CodeName means a directory entry name is empty, contains NUL or a path
	// separator, or is the relative jump segment "." or "..".
	CodeName Code = "illegal-name"
	// CodeDuplicate means two sibling directory entries share the same name.
	CodeDuplicate Code = "duplicate-entry"
	// CodeOrder means sibling entry names are not strictly increasing in raw
	// byte order.
	CodeOrder Code = "unsorted-entries"
	// CodeSymlinkEscape means a symlink target resolves outside the archive
	// root (absolute target or a ".." traversal that leaves the root).
	CodeSymlinkEscape Code = "symlink-escape"
	// CodeSymlinkCycle means symlink targets form a reference cycle.
	CodeSymlinkCycle Code = "symlink-cycle"
	// CodeLimit means a configured safety limit (string or archive size) was hit.
	CodeLimit Code = "limit-exceeded"
	// CodeIO means the underlying reader returned an unexpected I/O error.
	CodeIO Code = "io-error"
)

// ErrInvalid is the sentinel wrapped by every *Violation returned by the
// package. Callers can use errors.Is(err, nar.ErrInvalid) to distinguish
// policy rejections from unexpected failures.
var ErrInvalid = errors.New("nar: invalid NAR archive")

// Violation describes a single rejected NAR stream with enough location and
// classification information for an admission service to log or audit it.
type Violation struct {
	// Code is the stable machine-readable violation class.
	Code Code
	// Offset is the absolute byte offset in the stream where the violation
	// was detected (usually the start of the offending length prefix or the
	// exact bad byte). It is -1 when no stream position applies.
	Offset int64
	// Path is the archive-relative slash-separated path of the node involved,
	// when known. It is empty for the root stream-level checks.
	Path string
	// Detail is a human-readable explanation.
	Detail string
}

// Error implements the error interface.
func (e *Violation) Error() string {
	location := ""
	if e.Path != "" {
		location = " at " + e.Path
	}
	if e.Offset >= 0 {
		location += fmt.Sprintf(" [offset %d]", e.Offset)
	}
	return fmt.Sprintf("nar: %s%s: %s", e.Code, location, e.Detail)
}

// Unwrap exposes ErrInvalid so errors.Is(err, ErrInvalid) succeeds.
func (e *Violation) Unwrap() error { return ErrInvalid }

// AsViolation returns the *Violation contained in err, if any.
func AsViolation(err error) (*Violation, bool) {
	var violation *Violation
	if errors.As(err, &violation) {
		return violation, true
	}
	return nil, false
}

// CodeOf returns the Violation code of err, or an empty Code when err is not
// a NAR policy violation.
func CodeOf(err error) Code {
	if violation, ok := AsViolation(err); ok {
		return violation.Code
	}
	return ""
}

func newViolation(code Code, offset int64, path string, format string, args ...any) *Violation {
	return &Violation{
		Code:   code,
		Offset: offset,
		Path:   path,
		Detail: fmt.Sprintf(format, args...),
	}
}
