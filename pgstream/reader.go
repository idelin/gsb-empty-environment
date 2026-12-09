package pgstream

import (
	"errors"
	"io"
)

// DefaultReadBufferSize is the fixed scratch size used by ParseReader.
const DefaultReadBufferSize = 64 << 10

// ParseReader incrementally reads r using a fixed 64 KiB scratch buffer and
// feeds every fragment to parser. It returns the first protocol error or the
// error from handler. The parser itself does not retain a growing message or
// row history.
func ParseReader(r io.Reader, handler EventHandler, opts ...Option) error {
	parser := NewParser(handler, opts...)
	buffer := make([]byte, DefaultReadBufferSize)
	for {
		n, readErr := r.Read(buffer)
		if n > 0 {
			if err := parser.Feed(buffer[:n]); err != nil {
				return err
			}
		}
		if readErr != nil {
			if errors.Is(readErr, io.EOF) {
				return parser.Finish()
			}
			return readErr
		}
	}
}

// ParseBytes parses a complete in-memory stream with handler. It is convenient
// for tests and small fixtures; multi-gigabyte streams should use ParseReader
// or Feed with a streaming handler.
func ParseBytes(data []byte, handler EventHandler, opts ...Option) error {
	parser := NewParser(handler, opts...)
	if err := parser.Feed(data); err != nil {
		return err
	}
	return parser.Finish()
}

// Collector stores every event. It is intended for small protocol fixtures and
// tests, not for unbounded production streams.
type Collector struct {
	Events []Event
}

// Handle implements EventHandler.
func (c *Collector) Handle(event Event) error {
	c.Events = append(c.Events, CloneEvent(event))
	return nil
}

// ParseAll parses data and returns all logical events.
func ParseAll(data []byte, opts ...Option) ([]Event, error) {
	collector := &Collector{}
	err := ParseBytes(data, collector.Handle, opts...)
	return collector.Events, err
}
