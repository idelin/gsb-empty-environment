package quicsec

import "errors"

// MaxVarInt is the largest value representable by a QUIC variable-length
// integer: 2^62-1 (RFC 9000 section 16.1).
const MaxVarInt = uint64(1<<62 - 1)

// ErrVarIntOverflow is returned when a value cannot be encoded in 62 bits.
var ErrVarIntOverflow = errors.New("quicsec: variable-length integer exceeds 2^62-1")

// DecodeVarInt decodes a QUIC variable-length integer from the front of b.
// It returns the decoded value, the number of bytes consumed (1, 2, 4 or 8)
// and ErrTruncated when the buffer does not hold the full encoded integer.
func DecodeVarInt(b []byte) (value uint64, n int, err error) {
	if len(b) == 0 {
		return 0, 0, ErrTruncated
	}
	first := b[0]
	n = 1 << (first >> 6) // top two bits select 1, 2, 4 or 8 bytes
	if len(b) < n {
		return 0, 0, ErrTruncated
	}
	value = uint64(first & 0x3f)
	for i := 1; i < n; i++ {
		value = (value << 8) | uint64(b[i])
	}
	return value, n, nil
}

// VarIntLen reports the minimal number of bytes (1, 2, 4 or 8) required to
// encode v, or an error when v exceeds the 62-bit range.
func VarIntLen(v uint64) (int, error) {
	switch {
	case v <= 0x3f:
		return 1, nil
	case v <= 0x3fff:
		return 2, nil
	case v <= 0x3fffffff:
		return 4, nil
	case v <= MaxVarInt:
		return 8, nil
	default:
		return 0, ErrVarIntOverflow
	}
}

// AppendVarInt appends the minimal-length encoding of v to dst and returns
// the new slice. It returns ErrVarIntOverflow for values above MaxVarInt.
func AppendVarInt(dst []byte, v uint64) ([]byte, error) {
	switch {
	case v <= 0x3f:
		return append(dst, byte(v)), nil
	case v <= 0x3fff:
		return append(dst, byte(0x40|(v>>8)), byte(v)), nil
	case v <= 0x3fffffff:
		return append(dst,
			byte(0x80|(v>>24)),
			byte(v>>16),
			byte(v>>8),
			byte(v)), nil
	case v <= MaxVarInt:
		return append(dst,
			byte(0xc0|(v>>56)),
			byte(v>>48),
			byte(v>>40),
			byte(v>>32),
			byte(v>>24),
			byte(v>>16),
			byte(v>>8),
			byte(v)), nil
	default:
		return nil, ErrVarIntOverflow
	}
}

// EncodeVarInt returns the minimal-length encoding of v.
func EncodeVarInt(v uint64) ([]byte, error) {
	return AppendVarInt(make([]byte, 0, 8), v)
}
