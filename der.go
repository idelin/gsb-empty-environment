package bgpsec

import (
	"encoding/binary"
)

// Minimal strict DER (X.690 distinguished encoding) reader/writer used for
// RPKI RouteOriginAttestation (RFC 6482) objects. Only the universal tags and
// one context-specific constructed tag used by ROA are needed. The parser is
// hand-rolled so malformed TLVs (indefinite lengths, non-minimal lengths,
// overruns, trailing bytes) are rejected instead of being silently accepted.

const (
	derTagInteger             byte = 0x02
	derTagBitString           byte = 0x03
	derTagOctetString         byte = 0x04
	derTagSequence            byte = 0x30
	derTagContext0Constructed byte = 0xA0
)

// derItem is one parsed DER TLV.
type derItem struct {
	Tag         byte
	Constructed bool
	Content     []byte
}

// derCursor walks a DER content buffer.
type derCursor struct {
	b   []byte
	pos int
}

func newDERCursor(b []byte) *derCursor { return &derCursor{b: b} }

func (c *derCursor) done() bool { return c.pos >= len(c.b) }

// read parses the next TLV at the cursor and advances past it.
func (c *derCursor) read() (derItem, error) {
	tag, content, total, err := derReadTLV(c.b, c.pos)
	if err != nil {
		return derItem{}, err
	}
	c.pos += total
	return derItem{Tag: tag, Constructed: tag&0x20 != 0, Content: content}, nil
}

// derReadTLV parses one DER TLV starting at off in b. It returns the tag byte,
// the content slice (aliasing b), and the total TLV length.
func derReadTLV(b []byte, off int) (tag byte, content []byte, total int, err error) {
	if off < 0 || off >= len(b) {
		return 0, nil, 0, rejectf(CodeROAParse, "DER: TLV offset %d out of range (len=%d)", off, len(b))
	}
	tag = b[off]
	pos := off + 1
	if pos >= len(b) {
		return 0, nil, 0, rejectf(CodeROAParse, "DER: truncated length for tag 0x%02x", tag)
	}
	first := b[pos]
	pos++
	var length int
	if first < 0x80 {
		length = int(first)
	} else {
		n := int(first & 0x7F)
		if n == 0 {
			return 0, nil, 0, rejectf(CodeROAParse, "DER: indefinite-length encoding is not permitted")
		}
		if n > 4 {
			return 0, nil, 0, rejectf(CodeROAParse, "DER: length field too long (%d octets)", n)
		}
		if pos+n > len(b) {
			return 0, nil, 0, rejectf(CodeROAParse, "DER: truncated long length")
		}
		length = 0
		for i := 0; i < n; i++ {
			length = length<<8 | int(b[pos+i])
		}
		// Strict DER requires minimal length encoding.
		if n == 1 && length < 0x80 {
			return 0, nil, 0, rejectf(CodeROAParse, "DER: non-minimal length encoding")
		}
		if n > 1 && b[pos] == 0 {
			return 0, nil, 0, rejectf(CodeROAParse, "DER: non-minimal long length encoding")
		}
		pos += n
	}
	if length < 0 {
		return 0, nil, 0, rejectf(CodeROAParse, "DER: negative length")
	}
	if pos+length > len(b) {
		return 0, nil, 0, rejectf(CodeROAParse, "DER: TLV content overruns buffer (need %d at %d, have %d)", length, pos, len(b))
	}
	content = b[pos : pos+length]
	total = pos + length - off
	return tag, content, total, nil
}

// derUint decodes a positive DER INTEGER content into a uint64.
func derUint(content []byte) (uint64, error) {
	if len(content) == 0 {
		return 0, rejectf(CodeROAParse, "DER: empty INTEGER")
	}
	if len(content) > 8 {
		return 0, rejectf(CodeROAParse, "DER: INTEGER too large (%d octets)", len(content))
	}
	if content[0]&0x80 != 0 {
		return 0, rejectf(CodeROAParse, "DER: negative INTEGER is not supported")
	}
	var v uint64
	for _, b := range content {
		v = v<<8 | uint64(b)
	}
	return v, nil
}

// derBitString decodes a DER BIT STRING content, returning the number of
// unused trailing bits and the raw data octets.
func derBitString(content []byte) (unused int, data []byte, err error) {
	if len(content) < 1 {
		return 0, nil, rejectf(CodeROAParse, "DER: empty BIT STRING")
	}
	unused = int(content[0])
	if unused > 7 {
		return 0, nil, rejectf(CodeROAParse, "DER: BIT STRING unused-bits count %d out of range", unused)
	}
	data = content[1:]
	if len(data) == 0 && unused != 0 {
		return 0, nil, rejectf(CodeROAParse, "DER: BIT STRING with no data and nonzero unused bits")
	}
	if unused > 0 && len(data) > 0 {
		// The unused low-order bits of the final octet MUST be zero in a ROA prefix.
		if data[len(data)-1]&byte(0xFF>>(8-unused)) != 0 {
			return 0, nil, rejectf(CodeROAParse, "DER: BIT STRING has nonzero unused trailing bits")
		}
	}
	return unused, data, nil
}

// derEncodeLength emits a DER length octet sequence.
func derEncodeLength(n int) []byte {
	if n < 0x80 {
		return []byte{byte(n)}
	}
	var buf [4]byte
	binary.BigEndian.PutUint32(buf[:], uint32(n))
	i := 0
	for i < 3 && buf[i] == 0 {
		i++
	}
	out := []byte{byte(0x80 | (4 - i))}
	return append(out, buf[i:]...)
}

// derEncodeTLV wraps content in a TLV with the given tag.
func derEncodeTLV(tag byte, content []byte) []byte {
	out := []byte{tag}
	out = append(out, derEncodeLength(len(content))...)
	return append(out, content...)
}

// derEncodeInteger encodes a nonnegative integer as DER INTEGER.
func derEncodeInteger(v uint32) []byte {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], v)
	i := 0
	for i < 3 && b[i] == 0 {
		i++
	}
	raw := b[i:]
	if len(raw) > 0 && raw[0]&0x80 != 0 {
		raw = append([]byte{0}, raw...)
	}
	return derEncodeTLV(derTagInteger, raw)
}

func derEncodeOctetString(b []byte) []byte {
	return derEncodeTLV(derTagOctetString, b)
}

func derEncodeBitString(data []byte, unused int) []byte {
	content := append([]byte{byte(unused)}, data...)
	return derEncodeTLV(derTagBitString, content)
}
