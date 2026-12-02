package chm

import (
	"errors"
	"math"
)

// ENCINT is the CHM/ITSF variable-length integer encoding: big-endian groups
// of 7 data bits, where the high bit of every byte is the continuation flag
// (1 = another byte follows, 0 = final byte). It is distinct from LEB128 in
// that the 7-bit groups are transmitted most-significant group first.
var (
	errEncintTruncated    = errors.New("encint: truncated before terminal byte")
	errEncintNonCanonical = errors.New("encint: non-canonical leading zero group (0x80)")
	errEncintOverflow     = errors.New("encint: value exceeds 64 bits")
	errEncintEmptyWindow  = errors.New("encint: no bytes available")
)

// decodeEncint decodes one ENCINT from b[off:end]. It returns the decoded
// value and the offset of the first byte after the encoded integer.
//
// The decoder enforces the security invariants required by the gateway:
//   - a leading byte exactly 0x80 is a non-canonical leading zero group and
//     is rejected (the canonical encoding of zero is a single 0x00 byte);
//   - encodings longer than 10 bytes / values above math.MaxUint64 are
//     rejected instead of wrapping;
//   - a continuation sequence running past end is reported as truncated.
func decodeEncint(b []byte, off, end int) (uint64, int, error) {
	if off < 0 || end > len(b) || off > end {
		return 0, off, errEncintEmptyWindow
	}
	if off >= end {
		return 0, off, errEncintTruncated
	}
	if b[off] == 0x80 {
		return 0, off, errEncintNonCanonical
	}

	var value uint64
	p := off
	for byteIndex := 0; ; byteIndex++ {
		if p >= end {
			return 0, p, errEncintTruncated
		}
		if byteIndex >= 10 {
			return 0, p, errEncintOverflow
		}
		// Pre-shift overflow guard: if value already exceeds the largest
		// prefix that can be shifted by 7 bits without wrapping uint64,
		// no following 7-bit group can fit.
		if value > math.MaxUint64>>7 {
			return 0, p, errEncintOverflow
		}
		ch := b[p]
		value = (value << 7) | uint64(ch&0x7f)
		p++
		if ch&0x80 == 0 {
			return value, p, nil
		}
	}
}

// encodeEncint returns the canonical minimal ENCINT encoding of value.
// It is used by the synthetic image builder in tests.
func encodeEncint(value uint64) []byte {
	var groups []byte
	groups = append(groups, byte(value&0x7f))
	value >>= 7
	for value > 0 {
		groups = append(groups, byte(value&0x7f))
		value >>= 7
	}
	// groups[0] is the least-significant group; emit most-significant first
	// with the continuation bit set on every byte except the final one.
	out := make([]byte, len(groups))
	for j := 0; j < len(groups); j++ {
		group := groups[len(groups)-1-j]
		if j < len(groups)-1 {
			out[j] = group | 0x80
		} else {
			out[j] = group
		}
	}
	return out
}
