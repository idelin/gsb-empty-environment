package sbe

import (
	"encoding/binary"
	"errors"
	"io"
)

// cursor is an offset-aware buffered byte source. It never exposes the internal
// buffer to callers and reports the first absent byte for short reads.
type cursor struct {
	reader binary.ByteOrder
	source io.Reader
	buf    []byte
	pos    int
	end    int
	next   int64
	little bool
}

func newCursor(source io.Reader, order binary.ByteOrder, bufferSize int) *cursor {
	if order == nil {
		order = binary.LittleEndian
	}
	if bufferSize < 16 {
		bufferSize = 16
	}
	return &cursor{
		reader: order,
		source: source,
		buf:    make([]byte, bufferSize),
		little: order == binary.LittleEndian,
	}
}

func (c *cursor) Offset() int64 { return c.next }

func (c *cursor) SetOrder(order binary.ByteOrder) {
	if order != nil {
		c.reader = order
		c.little = order == binary.LittleEndian
	}
}

func (c *cursor) decodeU16(raw []byte) uint16 {
	if c.little {
		return uint16(raw[0]) | uint16(raw[1])<<8
	}
	return c.reader.Uint16(raw)
}

func (c *cursor) decodeU32(raw []byte) uint32 {
	if c.little {
		return uint32(raw[0]) | uint32(raw[1])<<8 | uint32(raw[2])<<16 | uint32(raw[3])<<24
	}
	return c.reader.Uint32(raw)
}

func (c *cursor) decodeU64(raw []byte) uint64 {
	if c.little {
		return uint64(raw[0]) | uint64(raw[1])<<8 | uint64(raw[2])<<16 | uint64(raw[3])<<24 |
			uint64(raw[4])<<32 | uint64(raw[5])<<40 | uint64(raw[6])<<48 | uint64(raw[7])<<56
	}
	return c.reader.Uint64(raw)
}

// readFull fills p. A clean EOF before any byte returns io.EOF. A partial read
// returns ErrTruncated at the absolute offset of the first missing byte.
func (c *cursor) readFull(p []byte) error {
	if len(p) == 0 {
		return nil
	}
	before := c.next

	if c.pos < c.end {
		n := copy(p, c.buf[c.pos:c.end])
		c.pos += n
		c.next += int64(n)
		p = p[n:]
	}

	for len(p) > 0 {
		if c.pos < c.end {
			n := copy(p, c.buf[c.pos:c.end])
			c.pos += n
			c.next += int64(n)
			p = p[n:]
			continue
		}

		c.pos = 0
		c.end = 0

		if len(p) >= len(c.buf) {
			n, err := c.source.Read(p)
			c.next += int64(n)
			p = p[n:]
			if len(p) == 0 {
				return nil
			}
			return c.readFailure(err, c.next, before)
		}

		n, err := c.source.Read(c.buf)
		c.end = n
		if n > 0 {
			copied := copy(p, c.buf[:n])
			c.pos = copied
			c.next += int64(copied)
			p = p[copied:]
			if len(p) == 0 {
				return nil
			}
		}
		if err != nil {
			return c.readFailure(err, c.next, before)
		}
		if n == 0 {
			return c.readFailure(io.EOF, c.next, before)
		}
	}
	return nil
}

func (c *cursor) readFailure(err error, missingOffset int64, before int64) error {
	if errors.Is(err, io.EOF) {
		return newParseErrorWrap(ErrTruncated, missingOffset, err, "unexpected end of SBE stream")
	}
	return newParseErrorWrap(ErrIO, missingOffset, err, "read failed")
}

func (c *cursor) skip(count int64) error {
	for count > 0 {
		if c.pos < c.end {
			available := int64(c.end - c.pos)
			n := available
			if n > count {
				n = count
			}
			c.pos += int(n)
			c.next += n
			count -= n
			continue
		}

		c.pos = 0
		c.end = 0
		want := int(count)
		if want > len(c.buf) {
			want = len(c.buf)
		}
		n, err := c.source.Read(c.buf[:want])
		c.next += int64(n)
		count -= int64(n)
		if count == 0 {
			return nil
		}
		if err != nil {
			return c.readFailure(err, c.next, c.next-int64(n))
		}
		if n == 0 {
			return c.readFailure(io.EOF, c.next, c.next)
		}
	}
	return nil
}

func (c *cursor) u8() (uint8, error) {
	if c.pos < c.end {
		value := c.buf[c.pos]
		c.pos++
		c.next++
		return value, nil
	}
	var raw [1]byte
	if err := c.readFull(raw[:]); err != nil {
		return 0, err
	}
	return raw[0], nil
}

func (c *cursor) u16() (uint16, error) {
	if c.end-c.pos >= 2 {
		value := c.decodeU16(c.buf[c.pos:])
		c.pos += 2
		c.next += 2
		return value, nil
	}
	var raw [2]byte
	if err := c.readFull(raw[:]); err != nil {
		return 0, err
	}
	return c.decodeU16(raw[:]), nil
}

func (c *cursor) u32() (uint32, error) {
	if c.end-c.pos >= 4 {
		value := c.decodeU32(c.buf[c.pos:])
		c.pos += 4
		c.next += 4
		return value, nil
	}
	var raw [4]byte
	if err := c.readFull(raw[:]); err != nil {
		return 0, err
	}
	return c.decodeU32(raw[:]), nil
}

func (c *cursor) u64() (uint64, error) {
	if c.end-c.pos >= 8 {
		value := c.decodeU64(c.buf[c.pos:])
		c.pos += 8
		c.next += 8
		return value, nil
	}
	var raw [8]byte
	if err := c.readFull(raw[:]); err != nil {
		return 0, err
	}
	return c.decodeU64(raw[:]), nil
}

func (c *cursor) readUint(kind Kind) (uint64, error) {
	switch kind {
	case KindBool, KindInt8, KindUint8, KindChar:
		value, err := c.u8()
		return uint64(value), err
	case KindInt16, KindUint16:
		value, err := c.u16()
		return uint64(value), err
	case KindInt32, KindUint32, KindFloat32:
		value, err := c.u32()
		return uint64(value), err
	case KindInt64, KindUint64, KindFloat64:
		return c.u64()
	default:
		return 0, newParseError(ErrSchema, c.Offset(), "unsupported unsigned width %s", kind)
	}
}
