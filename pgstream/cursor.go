package pgstream

import "encoding/binary"

// cursor reads one complete message payload. Its offsets are absolute stream
// offsets, which makes chunk boundaries irrelevant to reported positions.
type cursor struct {
	data []byte
	base int64
	pos  int
}

func newCursor(payload []byte, payloadOffset int64) *cursor {
	return &cursor{data: payload, base: payloadOffset}
}

func (c *cursor) offset() int64 { return c.base + int64(c.pos) }

func (c *cursor) remaining() int { return len(c.data) - c.pos }

func (c *cursor) readByte(what string) (byte, int64, error) {
	if c.pos >= len(c.data) {
		return 0, c.offset(), protocolError(CodeTruncated, ErrTruncated, c.offset(), "missing %s", what)
	}
	b := c.data[c.pos]
	off := c.offset()
	c.pos++
	return b, off, nil
}

func (c *cursor) readUint16(what string) (uint16, int64, error) {
	if c.remaining() < 2 {
		return 0, c.offset(), protocolError(CodeTruncated, ErrTruncated, c.offset(), "missing %s (uint16)", what)
	}
	off := c.offset()
	v := binary.BigEndian.Uint16(c.data[c.pos:])
	c.pos += 2
	return v, off, nil
}

func (c *cursor) readInt16(what string) (int16, int64, error) {
	v, off, err := c.readUint16(what)
	return int16(v), off, err
}

func (c *cursor) readUint32(what string) (uint32, int64, error) {
	if c.remaining() < 4 {
		return 0, c.offset(), protocolError(CodeTruncated, ErrTruncated, c.offset(), "missing %s (uint32)", what)
	}
	off := c.offset()
	v := binary.BigEndian.Uint32(c.data[c.pos:])
	c.pos += 4
	return v, off, nil
}

func (c *cursor) readInt32(what string) (int32, int64, error) {
	v, off, err := c.readUint32(what)
	return int32(v), off, err
}

// take returns a zero-copy slice of the payload. The returned slice aliases
// the parser's current input buffer and must not be retained beyond the
// synchronous event callback unless the caller copies it.
func (c *cursor) take(n int, what string) ([]byte, int64, error) {
	if n < 0 || c.remaining() < n {
		return nil, c.offset(), protocolError(CodeTruncated, ErrTruncated, c.offset(), "missing %d bytes for %s", n, what)
	}
	off := c.offset()
	out := c.data[c.pos : c.pos+n]
	c.pos += n
	return out, off, nil
}

// readCString reads a NUL-terminated string and returns an owned copy.
// A missing terminator is reported at the first byte beyond the payload.
func (c *cursor) readCString(what string) (string, int64, int64, error) {
	start := c.pos
	startOffset := c.offset()
	for c.pos < len(c.data) && c.data[c.pos] != 0 {
		c.pos++
	}
	if c.pos == len(c.data) {
		return "", startOffset, c.base + int64(len(c.data)),
			protocolError(CodeMissingTerminator, ErrMissingTerminator, c.base+int64(len(c.data)),
				"%s has no NUL terminator", what)
	}
	value := string(c.data[start:c.pos])
	terminatorOffset := c.offset()
	c.pos++
	return value, startOffset, terminatorOffset, nil
}
func (c *cursor) requireEnd(what string) error {
	if c.pos != len(c.data) {
		return protocolError(CodeInvalidMessage, ErrInvalidMessage, c.offset(),
			"unexpected %d trailing byte(s) after %s", c.remaining(), what)
	}
	return nil
}
