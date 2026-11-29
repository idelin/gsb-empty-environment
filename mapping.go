package exponentialhistogram

import (
	"errors"
	"fmt"
	"math"
	"math/bits"
	"strconv"
)

const (
	// DefaultMaxSize is the OpenTelemetry default bucket limit for each
	// positive and negative range.
	DefaultMaxSize = 160

	// DefaultMaxScale is the OpenTelemetry default maximum scale.
	DefaultMaxScale = 20

	// DefaultMinScale is the lowest scale used by the automatic downsampling
	// logic by default.
	DefaultMinScale = -10

	// MinMappingScale is the lowest scale accepted by MapToIndex. It is low
	// enough to cover every finite float64 exponent.
	MinMappingScale = -1074

	// MaxMappingScale is the highest scale accepted by MapToIndex. This is the
	// OpenTelemetry maximum scale.
	MaxMappingScale = 20
)

var (
	// ErrNonFinite is returned when a caller attempts to record NaN or an
	// infinity. Such values are never allowed to affect the histogram state.
	ErrNonFinite = errors.New("exponential histogram: value is not finite")

	// ErrInvalidValue is returned for values that cannot be represented by a
	// positive bucket (zero and negative values are handled separately by the
	// histogram itself).
	ErrInvalidValue = errors.New("exponential histogram: mapping requires a positive finite value")

	// ErrInvalidScale is returned when a scale is outside the supported range.
	ErrInvalidScale = errors.New("exponential histogram: invalid scale")

	// ErrInvalidConfig is returned for an invalid histogram configuration.
	ErrInvalidConfig = errors.New("exponential histogram: invalid configuration")

	// ErrCountMismatch is returned when imported bucket data is inconsistent.
	ErrCountMismatch = errors.New("exponential histogram: bucket counts do not match count")

	// ErrMaxSizeExceeded is returned when a distribution cannot be represented
	// with the configured maximum bucket count, even at the minimum scale.
	ErrMaxSizeExceeded = errors.New("exponential histogram: maximum bucket count exceeded")
)

// MapToIndex returns the index of the bucket whose interval is
// (base^index, base^(index+1)], where base = 2^(2^-scale).
//
// The value must be positive and finite. For scale <= 0 the mapping is done
// directly from the IEEE-754 exponent and significand. For scale > 0 the
// logarithmic mapping is followed by checks against both adjacent bucket
// boundaries, preventing transcendental rounding from assigning a value to
// the wrong side of a boundary.
func MapToIndex(value float64, scale int) (int, error) {
	if scale < MinMappingScale || scale > MaxMappingScale {
		return 0, fmt.Errorf("%w: %d", ErrInvalidScale, scale)
	}
	if value <= 0 || math.IsNaN(value) || math.IsInf(value, 0) {
		return 0, ErrInvalidValue
	}
	return mapToIndex(value, scale), nil
}

func mapToIndex(value float64, scale int) int {
	exponent, exactPower := binaryExponent(value)

	if scale <= 0 {
		shift := uint(-scale)
		if exactPower {
			// An exact power of two is on the shared lower/upper boundary.
			// Because intervals are left-open and right-closed, it belongs to
			// the preceding bucket. Only exponents divisible by
			// 2^(-scale) are actual bucket boundaries; other exact powers
			// remain inside a bucket.
			return ceilDivPow2(exponent, shift) - 1
		}
		return exponent >> shift
	}

	if exactPower {
		return (exponent << uint(scale)) - 1
	}

	scaleFactor := math.Ldexp(math.Log2E, scale)
	index := int(math.Floor(math.Log(value) * scaleFactor))

	// The logarithm can land one index away from an exact boundary because
	// several transcendental operations are involved. Verify both sides of
	// the candidate interval and correct locally. Exact powers of two have
	// already been handled above.
	for range 3 {
		lower := LowerBoundary(index, scale)
		if value <= lower {
			index--
			continue
		}
		upper := UpperBoundary(index, scale)
		if value > upper {
			index++
			continue
		}
		break
	}
	return index
}

// binaryExponent returns floor(log2(value)) and whether value is an exact
// power of two. The value must be positive and finite. Subnormals are
// normalized explicitly so that their effective exponent isn't reported as
// the IEEE-754 biased zero exponent.
func binaryExponent(value float64) (int, bool) {
	rawBits := math.Float64bits(value)
	biasedExponent := int((rawBits >> 52) & 0x7ff)
	fraction := rawBits & ((uint64(1) << 52) - 1)

	if biasedExponent != 0 {
		return biasedExponent - 1023, fraction == 0
	}

	// Subnormal: no implicit leading one. Shift the significand until its
	// highest set bit is at bit 52. Each shift decreases the effective
	// exponent by one, starting from the minimum normal exponent (-1022).
	shift := bits.LeadingZeros64(fraction) - 11
	exponent := -1022 - shift
	return exponent, fraction&(fraction-1) == 0
}

func ceilDivPow2(value int, shift uint) int {
	quotient := value >> shift
	if shift >= uint(strconv.IntSize) {
		if value == 0 {
			return quotient
		}
		return quotient + 1
	}
	mask := (int(1) << shift) - 1
	if value&mask != 0 {
		return quotient + 1
	}
	return quotient
}

func floorDivPow2(value int, shift uint) int {
	return value >> shift
}

// Base returns 2^(2^-scale), the exponential bucket base for scale.
func Base(scale int) float64 {
	return math.Exp2(math.Ldexp(1, -scale))
}

// LowerBoundary returns base^index, the exclusive lower boundary of the
// bucket identified by index.
func LowerBoundary(index, scale int) float64 {
	return math.Exp2(math.Ldexp(float64(index), -scale))
}

// UpperBoundary returns base^(index+1), the inclusive upper boundary of the
// bucket identified by index.
func UpperBoundary(index, scale int) float64 {
	return LowerBoundary(index+1, scale)
}
