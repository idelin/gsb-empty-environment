package syslog

// StreamDecoder is a stateful, chunk-oriented decoder for a mixed RFC 6587
// octet-counting and non-transparent RFC 5424 byte stream.
//
// A StreamDecoder is intended for one TLS connection or one byte stream. It is
// not safe for concurrent use by multiple goroutines; create one decoder per
// connection. Many independent decoders may run concurrently.
type StreamDecoder struct {
	parser *frameParser
}

// NewStreamDecoder creates a streaming decoder.
func NewStreamDecoder(options ...Option) *StreamDecoder {
	return &StreamDecoder{parser: newFrameParser(options...)}
}

// Push feeds one arbitrary network chunk and returns all complete events
// produced by that chunk. The returned events are owned by the caller.
//
// ParseError.Offset is absolute in the concatenated stream, so feeding the
// same bytes in any chunk partition yields the same event sequence and error
// offset as feeding them in one call.
func (d *StreamDecoder) Push(chunk []byte) ([]*Message, error) {
	if d == nil || d.parser == nil {
		return nil, ErrDecoderClosed
	}

	var events []*Message
	_, err := d.parser.feed(chunk, func(message *Message) {
		events = append(events, message)
	})
	return events, err
}

// Feed is an alias for Push.
func (d *StreamDecoder) Feed(chunk []byte) ([]*Message, error) {
	return d.Push(chunk)
}

// Write implements io.Writer. It consumes chunk and reports the number of
// bytes processed before a parse error. Use Push when the decoded events are
// needed directly.
func (d *StreamDecoder) Write(chunk []byte) (int, error) {
	if d == nil || d.parser == nil {
		return 0, ErrDecoderClosed
	}
	return d.parser.feed(chunk, func(*Message) {})
}

// Close marks the end of the byte stream and reports a truncated final frame.
// It is idempotent after a successful close.
func (d *StreamDecoder) Close() error {
	if d == nil || d.parser == nil {
		return ErrDecoderClosed
	}
	return d.parser.close()
}

// Parse decodes a complete mixed-framing stream in one call.
func Parse(data []byte, options ...Option) ([]*Message, error) {
	decoder := NewStreamDecoder(options...)
	events, err := decoder.Push(data)
	if err != nil {
		return events, err
	}
	if err := decoder.Close(); err != nil {
		return events, err
	}
	return events, nil
}

// ParseMessage decodes one unframed RFC 5424 message. The input must not
// contain RFC 6587 length prefixes or line delimiters.
func ParseMessage(data []byte, options ...Option) (*Message, error) {
	config := normalizeOptions(options)
	if len(data) > config.MaxMessageSize {
		return nil, &ParseError{
			Offset: int64(config.MaxMessageSize),
			Code:   CodeFrameTooLarge,
			Byte:   data[config.MaxMessageSize],
			Reason: "message exceeds maximum message size",
			Err:    ErrFrameTooLarge,
		}
	}

	parser := &messageParser{frameOffset: 0}
	for index, b := range data {
		if err := parser.feed(b, int64(index)); err != nil {
			return nil, err
		}
	}
	return parser.finish(int64(len(data)))
}
