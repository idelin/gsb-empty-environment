package rpcgssv3

import (
	"encoding/binary"
	"fmt"
	"unicode/utf8"
)

// XDRAlign is the XDR 4-byte alignment unit (RFC 4506).
const XDRAlign = 4

// XDRPadLen returns the number of zero padding bytes needed to align n bytes
// to a 4-byte XDR boundary.
func XDRPadLen(n int) int { return (XDRAlign - n%XDRAlign) % XDRAlign }

// Decoder is a strict, bounds-checked big-endian XDR decoder.
//
// Variable-length opaque/string fields consume their length prefix, data and
// alignment padding. Padding bytes are verified to be zero; non-zero padding
// is treated as a malformed frame (ErrNonZeroPadding).
type Decoder struct {
	b   []byte
	pos int
}

// NewDecoder wraps b for sequential XDR decoding.
func NewDecoder(b []byte) *Decoder { return &Decoder{b: b} }

// Pos returns the current decode offset.
func (d *Decoder) Pos() int { return d.pos }

// Remaining returns the number of unread bytes.
func (d *Decoder) Remaining() int { return len(d.b) - d.pos }

// Bytes returns the underlying buffer.
func (d *Decoder) Bytes() []byte { return d.b }

func (d *Decoder) ensure(n int) error {
	if n < 0 || d.pos+n > len(d.b) {
		return fmt.Errorf("%w: need %d bytes at offset %d, have %d", ErrShortMessage, n, d.pos, len(d.b)-d.pos)
	}
	return nil
}

// U32 reads an unsigned 32-bit big-endian integer.
func (d *Decoder) U32() (uint32, error) {
	if err := d.ensure(4); err != nil {
		return 0, err
	}
	v := binary.BigEndian.Uint32(d.b[d.pos:])
	d.pos += 4
	return v, nil
}

// U64 reads an unsigned 64-bit big-endian integer.
func (d *Decoder) U64() (uint64, error) {
	if err := d.ensure(8); err != nil {
		return 0, err
	}
	v := binary.BigEndian.Uint64(d.b[d.pos:])
	d.pos += 8
	return v, nil
}

// Bool reads an XDR boolean (non-zero U32 is true).
func (d *Decoder) Bool() (bool, error) {
	v, err := d.U32()
	if err != nil {
		return false, err
	}
	return v != 0, nil
}

// FixedBytes reads exactly n raw bytes without a length prefix or padding.
func (d *Decoder) FixedBytes(n int) ([]byte, error) {
	if err := d.ensure(n); err != nil {
		return nil, err
	}
	out := d.b[d.pos : d.pos+n]
	d.pos += n
	return out, nil
}

// Opaque reads an XDR variable-length opaque<max> field. max < 0 disables the
// length cap. The returned slice aliases the decoder buffer.
func (d *Decoder) Opaque(max int) ([]byte, error) {
	n, err := d.U32()
	if err != nil {
		return nil, err
	}
	if max >= 0 && int(n) > max {
		return nil, fmt.Errorf("%w: opaque length %d exceeds max %d", ErrFieldTooLong, n, max)
	}
	data, err := d.FixedBytes(int(n))
	if err != nil {
		return nil, err
	}
	pad := XDRPadLen(int(n))
	if pad > 0 {
		padding, err := d.FixedBytes(pad)
		if err != nil {
			return nil, err
		}
		for i, b := range padding {
			if b != 0 {
				return nil, fmt.Errorf("%w: padding byte %d at offset %d is 0x%02x",
					ErrNonZeroPadding, i, d.pos-pad+i, b)
			}
		}
	}
	return data, nil
}

// String reads an XDR string<max> and validates UTF-8.
func (d *Decoder) String(max int) (string, error) {
	data, err := d.Opaque(max)
	if err != nil {
		return "", err
	}
	if !utf8.Valid(data) {
		return "", fmt.Errorf("%w: %d bytes", ErrInvalidUTF8, len(data))
	}
	return string(data), nil
}

// Encoder is a small big-endian XDR encoder used by fixtures and gateway
// reply builders.
type Encoder struct {
	b []byte
}

// NewEncoder returns an empty XDR encoder.
func NewEncoder() *Encoder { return &Encoder{} }

// Bytes returns the encoded bytes.
func (e *Encoder) Bytes() []byte { return e.b }

// Len returns the encoded length.
func (e *Encoder) Len() int { return len(e.b) }

// U32 appends a 32-bit big-endian integer.
func (e *Encoder) U32(v uint32) *Encoder {
	var buf [4]byte
	binary.BigEndian.PutUint32(buf[:], v)
	e.b = append(e.b, buf[:]...)
	return e
}

// U64 appends a 64-bit big-endian integer.
func (e *Encoder) U64(v uint64) *Encoder {
	var buf [8]byte
	binary.BigEndian.PutUint64(buf[:], v)
	e.b = append(e.b, buf[:]...)
	return e
}

// Bool appends an XDR boolean.
func (e *Encoder) Bool(v bool) *Encoder {
	if v {
		return e.U32(1)
	}
	return e.U32(0)
}

// Raw appends raw bytes without encoding or padding.
func (e *Encoder) Raw(p []byte) *Encoder {
	e.b = append(e.b, p...)
	return e
}

// Opaque appends a variable-length opaque: length prefix, data and zero
// alignment padding.
func (e *Encoder) Opaque(p []byte) *Encoder {
	e.U32(uint32(len(p)))
	e.b = append(e.b, p...)
	for i := 0; i < XDRPadLen(len(p)); i++ {
		e.b = append(e.b, 0)
	}
	return e
}

// String appends an XDR string.
func (e *Encoder) String(s string) *Encoder { return e.Opaque([]byte(s)) }

// EncodePrivilegeIDs encodes a canonical privilege identifier set as a
// concatenation of big-endian uint32 IDs (the application-defined opaque
// carried by rpc_gss3_privs.privilege in this gateway's policy model).
func EncodePrivilegeIDs(ids []uint32) []byte {
	out := make([]byte, 0, 4*len(ids))
	var buf [4]byte
	for _, id := range ids {
		binary.BigEndian.PutUint32(buf[:], id)
		out = append(out, buf[:]...)
	}
	return out
}

// DecodePrivilegeIDs decodes the canonical privilege ID set produced by
// EncodePrivilegeIDs.
func DecodePrivilegeIDs(p []byte) ([]uint32, error) {
	if len(p)%4 != 0 {
		return nil, fmt.Errorf("%w: length %d is not a multiple of 4", ErrInvalidPrivilegeSet, len(p))
	}
	ids := make([]uint32, 0, len(p)/4)
	for i := 0; i < len(p); i += 4 {
		ids = append(ids, binary.BigEndian.Uint32(p[i:]))
	}
	return ids, nil
}
