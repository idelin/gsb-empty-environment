package arrowipc

import (
	"errors"
	"fmt"
	"io"
)

var (
	// ErrInvalidData reports an invalid Arrow array, schema or batch.
	ErrInvalidData = errors.New("arrowipc: invalid data")
	// ErrInvalidFrame reports malformed or non-conforming IPC framing,
	// FlatBuffers metadata or buffer metadata.
	ErrInvalidFrame = errors.New("arrowipc: invalid IPC frame")
	// ErrTruncated reports an unexpected end of input inside a frame.
	ErrTruncated = errors.New("arrowipc: truncated frame")
	// ErrEndOfStream is returned by ReadFrame after observing the EOS marker.
	// It also matches io.EOF.
	ErrEndOfStream = fmt.Errorf("arrowipc: end of IPC stream: %w", io.EOF)
	// ErrDictionary reports a missing, mismatched or out-of-range dictionary.
	ErrDictionary = errors.New("arrowipc: dictionary error")
)
