package avrosec

import (
	"errors"
	"unicode/utf8"
)

// maxVarintBytes is the maximum number of LEB128 bytes that can encode a
// 64-bit unsigned integer. The tenth byte may carry only the top payload bit.
const maxVarintBytes = 10

// Sentinel decoding errors. Callers can use errors.Is to classify them.
var (
	// ErrVarintTruncated means the varint ended before its terminal byte.
	ErrVarintTruncated = errors.New("avrosec: truncated varint")
	// ErrVarintTooLong means the varint needs more than maxVarintBytes bytes.
	ErrVarintTooLong = errors.New("avrosec: varint exceeds 10 bytes")
	// ErrVarintOverflow means a 10-byte varint carries bits outside uint64.
	ErrVarintOverflow = errors.New("avrosec: varint overflows uint64")
	// ErrShortBuffer means a length-prefixed value exceeds the remaining buffer.
	ErrShortBuffer = errors.New("avrosec: value exceeds remaining buffer")
	// ErrNegativeLength means a ZigZag-decoded length/count is negative.
	ErrNegativeLength = errors.New("avrosec: negative length or count")
	// ErrInvalidUTF8 means an Avro string is not valid UTF-8.
	ErrInvalidUTF8 = errors.New("avrosec: invalid UTF-8 string")
)

// readUvarint decodes an unsigned LEB128 varint with a hard 10-byte limit and
// explicit overflow checks so that malicious encodings can never trigger a
// 64-bit shift overflow or an out-of-bounds read. It returns the decoded
// value and the number of bytes consumed.
func readUvarint(buf []byte) (uint64, int, error) {
	var value uint64
	for i := 0; i < maxVarintBytes; i++ {
		if i >= len(buf) {
			return 0, i, ErrVarintTruncated
		}
		b := buf[i]
		if i == maxVarintBytes-1 {
			// The final allowed byte: continuation must be clear (an
			// eleventh byte would be required otherwise) and only payload
			// bit 63 (0x01) may be set.
			if b&0x80 != 0 {
				return 0, i + 1, ErrVarintTooLong
			}
			if b&0x7e != 0 {
				return 0, i + 1, ErrVarintOverflow
			}
			value |= uint64(b&0x01) << 63
			return value, i + 1, nil
		}
		if b&0x80 == 0 {
			value |= uint64(b) << (7 * i)
			return value, i + 1, nil
		}
		value |= uint64(b&0x7f) << (7 * i)
	}
	return 0, maxVarintBytes, ErrVarintTooLong
}

// zigzagDecode maps an unsigned ZigZag value to a signed int64. The mapping
// is bijective over the full uint64 range and cannot overflow.
func zigzagDecode(u uint64) int64 {
	return int64(u>>1) ^ -int64(u&1)
}

// zigzagEncode is the inverse of zigzagDecode; it is used by tests and the
// CLI fixtures.
func zigzagEncode(v int64) uint64 {
	return uint64(v<<1) ^ uint64(v>>63)
}

// cursor is a bounded, forward-only reader over a byte slice. Every read is
// checked against the buffer length, so a malformed length can never cause a
// slice out-of-range panic.
type cursor struct {
	buf []byte
	pos int
}

func (c *cursor) remaining() int {
	return len(c.buf) - c.pos
}

func (c *cursor) readByte() (byte, error) {
	if c.pos >= len(c.buf) {
		return 0, ErrVarintTruncated
	}
	b := c.buf[c.pos]
	c.pos++
	return b, nil
}

// uvarint reads one bounded unsigned varint. On error the cursor position is
// left at the start of the offending varint.
func (c *cursor) uvarint() (uint64, error) {
	value, n, err := readUvarint(c.buf[c.pos:])
	if err != nil {
		return 0, err
	}
	c.pos += n
	return value, nil
}

// long reads an Avro long (ZigZag varint) as int64.
func (c *cursor) long() (int64, error) {
	u, err := c.uvarint()
	if err != nil {
		return 0, err
	}
	return zigzagDecode(u), nil
}

// readLengthPrefixedBytes reads an Avro bytes/string payload: a ZigZag long
// length followed by exactly that many bytes.
func (c *cursor) readLengthPrefixedBytes() ([]byte, error) {
	length, err := c.long()
	if err != nil {
		return nil, err
	}
	if length < 0 {
		return nil, ErrNegativeLength
	}
	remaining := int64(len(c.buf) - c.pos)
	if length > remaining {
		return nil, ErrShortBuffer
	}
	start := c.pos
	c.pos += int(length)
	return c.buf[start:c.pos], nil
}

func (c *cursor) readString() (string, error) {
	raw, err := c.readLengthPrefixedBytes()
	if err != nil {
		return "", err
	}
	if !utf8.Valid(raw) {
		return "", ErrInvalidUTF8
	}
	return string(raw), nil
}

// readExact returns exactly n bytes without interpreting a length prefix.
func (c *cursor) readExact(n int64) ([]byte, error) {
	if n < 0 {
		return nil, ErrNegativeLength
	}
	remaining := int64(len(c.buf) - c.pos)
	if n > remaining {
		return nil, ErrShortBuffer
	}
	start := c.pos
	c.pos += int(n)
	return c.buf[start:c.pos], nil
}
