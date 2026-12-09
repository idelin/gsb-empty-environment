package sparql

import (
	"io"
)

// DefaultReadBufferSize is the fixed-size read buffer used by ParseReader.
// The parser itself retains only lexical/structural state and small pending
// suffixes.
const DefaultReadBufferSize = 32 * 1024

// ParseBytes parses a complete in-memory script and delivers events to handler.
// It is a convenience wrapper around NewStreamParser and Close.
func ParseBytes(data []byte, handler Handler, options ...Option) error {
	parser := NewStreamParser(handler, options...)
	if _, err := parser.Write(data); err != nil {
		return err
	}
	return parser.Close()
}

// ParseString parses a complete string script.
func ParseString(data string, handler Handler, options ...Option) error {
	return ParseBytes([]byte(data), handler, options...)
}

// ParseReader incrementally reads from r using fixed-size chunks. The chunk
// size does not affect the emitted event sequence.
func ParseReader(r io.Reader, handler Handler, options ...Option) error {
	parser := NewStreamParser(handler, options...)
	buffer := make([]byte, DefaultReadBufferSize)
	for {
		n, readErr := r.Read(buffer)
		if n > 0 {
			if _, writeErr := parser.Write(buffer[:n]); writeErr != nil {
				return writeErr
			}
		}
		if readErr == io.EOF {
			return parser.Close()
		}
		if readErr != nil {
			return readErr
		}
	}
}

// CollectEvents parses data and returns all events. This helper is intended
// for tests and bounded inputs; production processing of hundred-megabyte
// scripts should supply a streaming Handler.
func CollectEvents(data []byte, options ...Option) ([]Event, error) {
	collector := &CollectingHandler{}
	err := ParseBytes(data, collector, options...)
	return collector.Events, err
}

// CollectStringEvents parses a string and returns all events.
func CollectStringEvents(data string, options ...Option) ([]Event, error) {
	return CollectEvents([]byte(data), options...)
}
