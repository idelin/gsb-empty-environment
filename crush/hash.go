package crush

import "math/bits"

const (
	crushHashMix = uint32(0x5bd1e995)
	crushHashAdd = uint32(0xdeadbeef)
)

// Hash32x2 is the Ceph CRUSH 32-bit two-input mixing hash.
func Hash32x2(a, b uint32) uint32 {
	a ^= crushHashAdd
	b ^= crushHashAdd
	a *= crushHashMix
	b *= crushHashMix
	a ^= a >> 24
	b ^= b >> 24
	return a ^ b
}

// Hash32x3 is the deterministic three-input CRUSH hash used by straw2:
// Hash32x2(Hash32x2(a, b), c).
func Hash32x3(a, b, c uint32) uint32 {
	return Hash32x2(Hash32x2(a, b), c)
}

// CrushHash32_3 mirrors the name used in Ceph's implementation.
func CrushHash32_3(a, b, c uint32) uint32 { return Hash32x3(a, b, c) }

const (
	logQ        = 32
	logOne      = uint64(1) << logQ
	logTwoConst = uint64(2977044472) // round(ln(2) * 2^32)
)

// negativeLogHash returns -ln(hash/2^32) in Q32.32.  The value is monotonically
// increasing as hash decreases, which is exactly what straw2 needs: the item
// with the smallest -ln(u)/weight wins.  The implementation uses only integer
// arithmetic, so its result is identical on every Go platform.
func negativeLogHash(hash uint32) uint64 {
	if hash == 0 {
		// ln(0) is undefined.  Give this astronomically rare draw the worst
		// possible score rather than introducing platform-dependent Inf.
		return ^uint64(0)
	}

	exp := bits.Len32(hash) - 1
	// mantissa is hash / 2^exp in [1, 2), represented with 32 fractional bits.
	mantissa := uint64(hash) << (logQ - exp)
	denominator := mantissa + logOne

	// z = (m-1)/(m+1), in [0, 1/3), represented in Q32.32.
	numerator := mantissa - logOne
	hi := numerator >> 32
	lo := numerator << 32
	z, _ := bits.Div64(hi, lo, denominator)

	// ln(m) = 2 * (z + z^3/3 + z^5/5 + ...).
	z2 := mulQ32(z, z)
	power := z
	sum := z
	for divisor := uint64(3); ; divisor += 2 {
		power = mulQ32(power, z2)
		term := power / divisor
		if term == 0 {
			break
		}
		sum += term
	}
	lnMantissa := 2 * sum

	// -ln(hash/2^32) = (32-exp)*ln(2) - ln(mantissa).
	base := uint64(32-exp) * logTwoConst
	if lnMantissa >= base {
		return 0
	}
	return base - lnMantissa
}

func mulQ32(a, b uint64) uint64 {
	hi, lo := bits.Mul64(a, b)
	return lo>>32 | hi<<32
}

// fractionLess reports a/wA < b/wB without floating point arithmetic.
func fractionLess(a, wA, b, wB uint64) bool {
	aHi, aLo := bits.Mul64(a, wB)
	bHi, bLo := bits.Mul64(b, wA)
	if aHi != bHi {
		return aHi < bHi
	}
	return aLo < bLo
}
