package sbe

import (
	"io"
	"sync"
	"sync/atomic"
)

// StreamParser receives arbitrarily segmented byte slices through Feed and
// emits the same event sequence as Decode on the complete byte stream.
//
// Events are delivered from the internal parser goroutine. Feed applies
// backpressure through the internal pipe. Close waits for all buffered bytes
// to be decoded and returns the terminal parser error.
type StreamParser struct {
	writer *io.PipeWriter
	done   chan struct{}
	err    atomic.Pointer[error]
	close  sync.Once
}

var _ io.Writer = (*StreamParser)(nil)
var _ io.Closer = (*StreamParser)(nil)

// NewStream creates a push parser for one schema.
func NewStream(schema *Schema, handler Handler, options ...Option) (*StreamParser, error) {
	if schema == nil {
		return nil, newParseError(ErrSchema, 0, "nil schema")
	}
	if err := schema.Compile(); err != nil {
		return nil, err
	}
	registry := NewRegistry()
	if err := registry.Add(schema); err != nil {
		return nil, err
	}
	return newStreamRegistry(registry, handler, options...)
}

// NewStreamRegistry creates a push parser that resolves frame schema ids.
func NewStreamRegistry(registry *Registry, handler Handler, options ...Option) (*StreamParser, error) {
	if registry == nil {
		return nil, newParseError(ErrSchema, 0, "nil schema registry")
	}
	if handler == nil {
		return nil, newParseError(ErrSchema, 0, "nil event handler")
	}
	return newStreamRegistry(registry, handler, options...)
}

func newStreamRegistry(registry *Registry, handler Handler, options ...Option) (*StreamParser, error) {
	pipeReader, pipeWriter := io.Pipe()
	stream := &StreamParser{
		writer: pipeWriter,
		done:   make(chan struct{}),
	}

	go func() {
		err := DecodeRegistry(pipeReader, registry, handler, options...)
		stream.storeError(err)
		_ = pipeWriter.CloseWithError(err)
		close(stream.done)
	}()
	return stream, nil
}

// Feed appends one arbitrary input segment. It returns the number of bytes
// accepted by the stream pipe.
func (s *StreamParser) Feed(p []byte) (int, error) {
	if err := s.Err(); err != nil {
		return 0, err
	}
	n, err := s.writer.Write(p)
	if err != nil {
		if terminal := s.Err(); terminal != nil {
			return n, terminal
		}
		return n, err
	}
	return n, nil
}

// Write implements io.Writer by forwarding one segment to Feed.
func (s *StreamParser) Write(p []byte) (int, error) {
	return s.Feed(p)
}

// Close signals end of input and waits for decoding to finish. It returns the
// terminal parse error, or nil when every complete message was decoded.
func (s *StreamParser) Close() error {
	s.close.Do(func() {
		_ = s.writer.Close()
	})
	<-s.done
	return s.Err()
}

// Err returns the terminal parser error, if parsing has finished.
func (s *StreamParser) Err() error {
	pointer := s.err.Load()
	if pointer == nil {
		return nil
	}
	return *pointer
}

func (s *StreamParser) storeError(err error) {
	s.err.Store(&err)
}
