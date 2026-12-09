package kdl

import (
	"io"
)

// Parse parses a complete byte slice and delivers events to handler.
func Parse(data []byte, handler Handler, options ...Option) error {
	parser := NewParser(handler, options...)
	if err := parser.Feed(data); err != nil {
		return err
	}
	return parser.Close()
}

// ParseChunks feeds chunks in order and closes the parser. Chunk boundaries
// may be arbitrary, including one byte per call.
func ParseChunks(chunks [][]byte, handler Handler, options ...Option) error {
	parser := NewParser(handler, options...)
	for _, chunk := range chunks {
		if err := parser.Feed(chunk); err != nil {
			return err
		}
	}
	return parser.Close()
}

// ParseReader streams fixed-size reads from r without retaining the complete
// document. The parser's own resident state remains proportional to nesting
// depth and the active token.
func ParseReader(r io.Reader, handler Handler, options ...Option) error {
	parser := NewParser(handler, options...)
	buffer := make([]byte, 32*1024)
	for {
		n, readErr := r.Read(buffer)
		if n > 0 {
			if err := parser.Feed(buffer[:n]); err != nil {
				return err
			}
		}
		if readErr == io.EOF {
			break
		}
		if readErr != nil {
			return readErr
		}
	}
	return parser.Close()
}
