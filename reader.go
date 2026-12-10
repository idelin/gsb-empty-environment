package syslog

import (
	"errors"
	"io"
)

const defaultReaderBufferSize = 4096

// Decoder pulls RFC 5424 events from an io.Reader. The underlying reader may
// return arbitrary chunk boundaries; the decoder preserves framing state.
type Decoder struct {
	reader io.Reader
	stream *StreamDecoder
	buffer []byte
	queued []*Message
	err    error
}

// NewDecoder creates a pull-based decoder.
func NewDecoder(reader io.Reader, options ...Option) *Decoder {
	return &Decoder{
		reader: reader,
		stream: NewStreamDecoder(options...),
		buffer: make([]byte, defaultReaderBufferSize),
	}
}

// Next returns the next event. At clean end of stream it returns io.EOF.
// A *ParseError is returned with an absolute stream offset.
func (d *Decoder) Next() (*Message, error) {
	for len(d.queued) == 0 && d.err == nil {
		n, readErr := d.reader.Read(d.buffer)
		if n > 0 {
			events, decodeErr := d.stream.Push(d.buffer[:n])
			d.queued = append(d.queued, events...)
			if decodeErr != nil {
				d.err = decodeErr
				break
			}
		}

		if readErr != nil {
			if errors.Is(readErr, io.EOF) {
				if closeErr := d.stream.Close(); closeErr != nil {
					d.err = closeErr
				} else {
					d.err = io.EOF
				}
			} else {
				d.err = readErr
			}
			break
		}
	}

	if len(d.queued) > 0 {
		message := d.queued[0]
		d.queued = d.queued[1:]
		return message, nil
	}
	return nil, d.err
}

// Decode is an alias for Next.
func (d *Decoder) Decode() (*Message, error) {
	return d.Next()
}

// ReadAll decodes every event from reader until io.EOF.
func ReadAll(reader io.Reader, options ...Option) ([]*Message, error) {
	decoder := NewDecoder(reader, options...)
	var events []*Message
	for {
		message, err := decoder.Next()
		if errors.Is(err, io.EOF) {
			return events, nil
		}
		if err != nil {
			return events, err
		}
		events = append(events, message)
	}
}
