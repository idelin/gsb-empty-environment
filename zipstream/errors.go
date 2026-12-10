// Package zipstream implements a dependency-free, incremental parser for
// sequential ZIP local-entry streams.
//
// It is aimed at distribution audit gateways that receive an archive as an
// arbitrary byte sequence: chunks may be split at any boundary (down to a
// single byte), the central directory is unavailable because the stream is
// consumed forward, and entries may carry streaming data descriptors
// (12-byte unsigned or 16-byte signed) plus ZIP64 extended-length extra
// fields.
//
// The core entry point is [Parser]. Feed bytes with [Parser.Feed] as they
// arrive; entry metadata, streamed payload chunks and final verified
// metadata are delivered through a [Handler]. [Parser.Finish] signals
// end-of-stream and reports truncation. Every format or validation failure
// is returned as an [*Error] carrying the precise absolute stream offset.
package zipstream

import (
	"errors"
	"fmt"
)

// Sentinel failure categories. Use [errors.Is] to classify a returned error
// and [AsError] to obtain the precise byte offset.
var (
	// ErrTruncated means the stream ended while a header, payload or
	// descriptor was still incomplete.
	ErrTruncated = errors.New("zipstream: truncated stream")

	// ErrBadSignature means an unexpected magic value was encountered at a
	// structural boundary.
	ErrBadSignature = errors.New("zipstream: bad signature")

	// ErrUnsupportedMethod means a compression method outside Store (0) and
	// Deflate (8) was requested.
	ErrUnsupportedMethod = errors.New("zipstream: unsupported compression method")

	// ErrEncrypted means the encryption flag (general purpose bit 0) is set.
	ErrEncrypted = errors.New("zipstream: encrypted entries are not supported")

	// ErrBadHeader means a local file header or its flags are malformed.
	ErrBadHeader = errors.New("zipstream: malformed local file header")

	// ErrBadExtra means an extra field block (including ZIP64 0x0001 data)
	// is malformed or inconsistent.
	ErrBadExtra = errors.New("zipstream: malformed extra field")

	// ErrUnsafePath means an entry name contains a path traversal component,
	// an absolute path or another forbidden nesting construct.
	ErrUnsafePath = errors.New("zipstream: unsafe entry path")

	// ErrLengthMismatch means front header, data descriptor and/or observed
	// payload lengths disagree.
	ErrLengthMismatch = errors.New("zipstream: length mismatch")

	// ErrChecksum means the CRC-32 of the streamed payload does not match the
	// value declared by the local header or data descriptor.
	ErrChecksum = errors.New("zipstream: checksum mismatch")

	// ErrDeflate means the raw DEFLATE payload could not be decoded.
	ErrDeflate = errors.New("zipstream: deflate decode failure")

	// ErrAmbiguous means a length-less stored entry cannot be delimited
	// unambiguously (an unsigned descriptor without front lengths).
	ErrAmbiguous = errors.New("zipstream: ambiguous entry boundary")
)

// Error is a parse or validation failure annotated with the absolute byte
// offset in the fed stream where the violation was detected.
type Error struct {
	// Offset is the zero-based absolute byte offset associated with the
	// failure (field start, structure start or EOF position for truncation).
	Offset int64

	// Kind is one of the package sentinel errors.
	Kind error

	// Message is a human-readable description including observed values.
	Message string
}

// Error implements error.
func (e *Error) Error() string {
	return fmt.Sprintf("zipstream: %v at offset %d: %s", e.Kind, e.Offset, e.Message)
}

// Unwrap exposes the sentinel category so errors.Is works.
func (e *Error) Unwrap() error { return e.Kind }

// AsError returns the *Error carried by err, if any.
func AsError(err error) (*Error, bool) {
	var pe *Error
	if errors.As(err, &pe) {
		return pe, true
	}
	return nil, false
}

func newError(offset int64, kind error, format string, args ...any) *Error {
	return &Error{
		Offset:  offset,
		Kind:    kind,
		Message: fmt.Sprintf(format, args...),
	}
}
