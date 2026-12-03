package ipam

import (
	"math/bits"
)

// Uint128 is an unsigned 128-bit integer built exclusively from the
// standard library. Every arithmetic helper reports overflow instead of
// silently wrapping, so subnet offset mapping cannot produce an incorrect
// address when an IPv6 range spans the full 128-bit address space.
type Uint128 struct {
	Hi, Lo uint64
}

// U128 builds a Uint128 from two 64-bit halves.
func U128(hi, lo uint64) Uint128 { return Uint128{Hi: hi, Lo: lo} }

// U128From64 widens a uint64 to Uint128.
func U128From64(v uint64) Uint128 { return Uint128{Lo: v} }

// Zero128 is the zero value.
func Zero128() Uint128 { return Uint128{} }

// IsZero reports whether the value is zero.
func (u Uint128) IsZero() bool { return u.Hi == 0 && u.Lo == 0 }

// Equals compares two values.
func (u Uint128) Equals(o Uint128) bool { return u.Hi == o.Hi && u.Lo == o.Lo }

// Cmp returns -1, 0 or 1 like bytes.Compare.
func (u Uint128) Cmp(o Uint128) int {
	if u.Hi != o.Hi {
		if u.Hi < o.Hi {
			return -1
		}
		return 1
	}
	if u.Lo != o.Lo {
		if u.Lo < o.Lo {
			return -1
		}
		return 1
	}
	return 0
}

// Add returns u+o and reports overflow (the result exceeds 2^128-1).
func (u Uint128) Add(o Uint128) (Uint128, bool) {
	lo, carry := bits.Add64(u.Lo, o.Lo, 0)
	hi, carry2 := bits.Add64(u.Hi, o.Hi, carry)
	return Uint128{Hi: hi, Lo: lo}, carry2 == 1
}

// Sub returns u-o and reports underflow (o > u).
func (u Uint128) Sub(o Uint128) (Uint128, bool) {
	lo, borrow := bits.Sub64(u.Lo, o.Lo, 0)
	hi, borrow2 := bits.Sub64(u.Hi, o.Hi, borrow)
	return Uint128{Hi: hi, Lo: lo}, borrow2 != 0
}

// Inc returns u+1 and reports overflow.
func (u Uint128) Inc() (Uint128, bool) {
	lo, carry := bits.Add64(u.Lo, 1, 0)
	hi := u.Hi
	if carry != 0 {
		hi++
	}
	return Uint128{Hi: hi, Lo: lo}, hi == 0 && carry != 0
}

// Lsh returns u << k for 0 <= k <= 128. Shifts >= 128 yield zero.
func (u Uint128) Lsh(k uint) Uint128 {
	switch {
	case k >= 128:
		return Uint128{}
	case k == 0:
		return u
	case k >= 64:
		return Uint128{Hi: u.Lo << (k - 64)}
	default:
		return Uint128{Hi: (u.Hi << k) | (u.Lo >> (64 - k)), Lo: u.Lo << k}
	}
}

// Rsh returns u >> k for 0 <= k <= 128.
func (u Uint128) Rsh(k uint) Uint128 {
	switch {
	case k >= 128:
		return Uint128{}
	case k == 0:
		return u
	case k >= 64:
		return Uint128{Lo: u.Hi >> (k - 64)}
	default:
		return Uint128{Hi: u.Hi >> k, Lo: (u.Lo >> k) | (u.Hi << (64 - k))}
	}
}

// Mul returns u*o and reports overflow beyond 128 bits.
func (u Uint128) Mul(o Uint128) (Uint128, bool) {
	hi01, lo01 := bits.Mul64(u.Lo, o.Lo)
	hi1, cross1 := bits.Mul64(u.Hi, o.Lo)
	hi2, cross2 := bits.Mul64(u.Lo, o.Hi)
	hi, carry := bits.Add64(hi01, cross1, 0)
	hi, carry2 := bits.Add64(hi, cross2, 0)
	// Any discarded high half, a non-zero high*high product, or a carry
	// out of the high word means the result does not fit in 128 bits.
	overflow := hi1 != 0 || hi2 != 0 || (u.Hi != 0 && o.Hi != 0) || carry != 0 || carry2 != 0
	return Uint128{Hi: hi, Lo: lo01}, overflow
}

// Div returns the quotient u/d. It panics-free reports ok=false for a zero
// divisor. The remainder is available with Rem.
func (u Uint128) Div(d Uint128) (q Uint128, ok bool) {
	if d.IsZero() {
		return Uint128{}, false
	}
	if d.Hi == 0 {
		// Fast path: divide the two 64-bit halves in sequence so the
		// bits.Div64 precondition (hi word < divisor) always holds.
		hiQ, hiR := bits.Div64(0, u.Hi, d.Lo)
		loQ, _ := bits.Div64(hiR, u.Lo, d.Lo)
		return Uint128{Hi: hiQ, Lo: loQ}, true
	}
	// Slow path: binary long division for genuinely wide divisors.
	var quotient Uint128
	remainder := Uint128{}
	for bit := uint(127); ; bit-- {
		remainder = shiftInBit(remainder, bitOf(u, bit))
		if remainder.Cmp(d) >= 0 {
			remainder, _ = remainder.Sub(d)
			quotient = setBit128(quotient, bit)
		}
		if bit == 0 {
			break
		}
	}
	return quotient, true
}

// Rem returns u mod d.
func (u Uint128) Rem(d Uint128) (Uint128, bool) {
	q, ok := u.Div(d)
	if !ok {
		return Uint128{}, false
	}
	prod, _ := q.Mul(d)
	r, _ := u.Sub(prod)
	return r, true
}

func shiftInBit(u Uint128, b uint64) Uint128 {
	u.Hi = (u.Hi << 1) | (u.Lo >> 63)
	u.Lo = (u.Lo << 1) | (b & 1)
	return u
}

func bitOf(u Uint128, bit uint) uint64 {
	if bit >= 64 {
		return (u.Hi >> (bit - 64)) & 1
	}
	return (u.Lo >> bit) & 1
}

func setBit128(u Uint128, bit uint) Uint128 {
	if bit >= 64 {
		u.Hi |= 1 << (bit - 64)
	} else {
		u.Lo |= 1 << bit
	}
	return u
}

// Bit reports the value (0/1) of bit k (0 = least significant).
func (u Uint128) Bit(k uint) uint { return uint(bitOf(u, k)) }

// FromBytes copies a big-endian byte slice (up to 16 bytes) into a value.
// Shorter slices are zero-padded on the left.
func U128FromBytes(b []byte) Uint128 {
	var buf [16]byte
	n := len(b)
	if n > 16 {
		n = 16
	}
	// Right-align short inputs; bytes [0:8] then feed Hi and [8:16] Lo.
	copy(buf[16-n:], b[:n])
	return Uint128{
		Hi: be64(buf[0:8]),
		Lo: be64(buf[8:16]),
	}
}

func be64(b []byte) uint64 {
	return uint64(b[0])<<56 | uint64(b[1])<<48 | uint64(b[2])<<40 |
		uint64(b[3])<<32 | uint64(b[4])<<24 | uint64(b[5])<<16 |
		uint64(b[6])<<8 | uint64(b[7])
}

// ToBytes renders the value as a 16-byte big-endian slice.
func (u Uint128) ToBytes() [16]byte {
	var b [16]byte
	for i := 0; i < 8; i++ {
		b[7-i] = byte(u.Hi >> (i * 8))
		b[15-i] = byte(u.Lo >> (i * 8))
	}
	return b
}

// String renders the value in decimal without relying on big.Int.
func (u Uint128) String() string {
	if u.IsZero() {
		return "0"
	}
	var digits [40]byte
	pos := len(digits)
	for !u.IsZero() {
		q, r := divMod10(u)
		pos--
		digits[pos] = byte('0' + r)
		u = q
	}
	return string(digits[pos:])
}

// divMod10 returns (u/10, u%10) using 64-bit hardware division.
func divMod10(u Uint128) (Uint128, uint64) {
	if u.Hi == 0 {
		return Uint128{Lo: u.Lo / 10}, u.Lo % 10
	}
	hiQ, hiR := bits.Div64(0, u.Hi, 10)
	loQ, loR := bits.Div64(hiR, u.Lo, 10)
	return Uint128{Hi: hiQ, Lo: loQ}, loR
}
