// Package mqtt5sec provides an offline, importable MQTT 5.0 security toolbox:
// binary packet decoding, a SCRAM-SHA-256 enhanced-authentication state
// machine and strict topic/ACL isolation checks.
//
// The package only depends on the Go standard library and never performs any
// network I/O on its own.
package mqtt5sec

import "errors"

// Maximum value encodable in an MQTT 5.0 Variable Byte Integer (28 bits).
const MaxVarIntValue uint32 = 268_435_455

var (
	// ErrVarIntTooLong is returned when a Variable Byte Integer uses more than
	// four bytes, or the fourth byte still has its continuation bit set.
	ErrVarIntTooLong = errors.New("mqtt5sec: variable byte integer exceeds four bytes")
	// ErrVarIntNonCanonical is returned when a shorter encoding exists
	// (a continuation byte that contributes zero value, e.g. 0x80 0x00).
	ErrVarIntNonCanonical = errors.New("mqtt5sec: non-canonical variable byte integer encoding")
	// ErrVarIntTruncated is returned when the input ends while the
	// continuation bit still requests another byte.
	ErrVarIntTruncated = errors.New("mqtt5sec: truncated variable byte integer")
)

// DecodeVarInt decodes an MQTT 5.0 Variable Byte Integer from the start of b.
// It returns the decoded value and the number of bytes consumed.
//
// It enforces the wire rules from MQTT 5.0 section 1.5.5: at most four bytes,
// a maximum value of 268435455, no continuation bit on the fourth byte and no
// non-canonical encodings (trailing zero continuation bytes).
func DecodeVarInt(b []byte) (value uint32, n int, err error) {
	var multiplier uint32 = 1
	for i := 0; i < 4; i++ {
		if i >= len(b) {
			return 0, 0, ErrVarIntTruncated
		}
		encodedByte := b[i]
		value += uint32(encodedByte&0x7f) * multiplier
		multiplier *= 128
		if encodedByte&0x80 == 0 {
			// A final continuation byte encoding zero (e.g. 0x80 0x00) adds
			// nothing to the value, so a strictly shorter encoding existed.
			if i > 0 && encodedByte&0x7f == 0 {
				return 0, 0, ErrVarIntNonCanonical
			}
			return value, i + 1, nil
		}
	}
	// Continuation bit still set on the fourth byte: a fifth byte would be
	// required, which exceeds the four-byte limit.
	return 0, 0, ErrVarIntTooLong
}

// EncodeVarInt encodes value using the minimal (canonical) Variable Byte
// Integer representation. It returns ErrVarIntTooLong for values above
// MaxVarIntValue.
func EncodeVarInt(value uint32) ([]byte, error) {
	if value > MaxVarIntValue {
		return nil, ErrVarIntTooLong
	}
	out := make([]byte, 0, 4)
	for {
		encodedByte := byte(value % 128)
		value /= 128
		if value > 0 {
			encodedByte |= 0x80
		}
		out = append(out, encodedByte)
		if value == 0 {
			return out, nil
		}
	}
}
