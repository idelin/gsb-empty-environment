package resource

import (
	"errors"
	"fmt"
	"math/big"
	"strings"
)

// Quantity is an exact, arbitrary precision resource quantity.
//
// It mirrors the subset of the Kubernetes resource.Quantity contract that an
// admission controller needs: every supported suffix (decimal SI, binary,
// milli and plain integers) is represented as an exact rational number, so no
// precision is lost when defaulting resources or comparing against
// LimitRange / ResourceQuota bounds.
type Quantity struct {
	value *big.Rat
}

// Zero returns the exact zero quantity.
func Zero() Quantity {
	return Quantity{value: new(big.Rat)}
}

// FromInt builds a quantity from an integer number of base units.
func FromInt(v int64) Quantity {
	return Quantity{value: big.NewRat(v, 1)}
}

// ParseQuantity parses Kubernetes quantity strings such as "100m", "1.5",
// "2Gi", "1000M" or "1e3". It accepts every decimal and binary suffix used by
// the Kubernetes resource model.
func ParseQuantity(s string) (Quantity, error) {
	raw := strings.TrimSpace(s)
	if raw == "" {
		return Quantity{}, errors.New("resource: empty quantity")
	}

	// Exponential notation never carries a unit suffix.
	if hasExponent(raw) {
		r, ok := new(big.Rat).SetString(raw)
		if !ok {
			return Quantity{}, fmt.Errorf("resource: invalid quantity %q", s)
		}
		if r.Sign() < 0 {
			return Quantity{}, fmt.Errorf("resource: negative quantity %q is not allowed", s)
		}
		return Quantity{value: r}, nil
	}

	split := splitNumberSuffix(raw)
	numPart, suffix := splitParts(raw, split)
	r, ok := new(big.Rat).SetString(numPart)
	if !ok {
		return Quantity{}, fmt.Errorf("resource: invalid quantity %q", s)
	}
	if factor, found := suffixFactor(suffix); found {
		r.Mul(r, factor)
	} else if suffix != "" {
		return Quantity{}, fmt.Errorf("resource: unknown quantity suffix %q in %q", suffix, s)
	}
	if r.Sign() < 0 {
		return Quantity{}, fmt.Errorf("resource: negative quantity %q is not allowed", s)
	}
	return Quantity{value: r}, nil
}

// MustParse parses a quantity and panics on failure. It is intended for tests
// and hard-coded specifications.
func MustParse(s string) Quantity {
	q, err := ParseQuantity(s)
	if err != nil {
		panic(err)
	}
	return q
}

func (q Quantity) rat() *big.Rat {
	if q.value == nil {
		return new(big.Rat)
	}
	return q.value
}

// Rat returns a copy of the underlying exact rational value.
func (q Quantity) Rat() *big.Rat {
	return new(big.Rat).Set(q.rat())
}

// IsZero reports whether the quantity equals zero.
func (q Quantity) IsZero() bool {
	return q.rat().Sign() == 0
}

// Sign returns -1, 0 or +1 like math/big.
func (q Quantity) Sign() int {
	return q.rat().Sign()
}

// Add returns q+other.
func (q Quantity) Add(other Quantity) Quantity {
	return Quantity{value: new(big.Rat).Add(q.rat(), other.rat())}
}

// Sub returns q-other.
func (q Quantity) Sub(other Quantity) Quantity {
	return Quantity{value: new(big.Rat).Sub(q.rat(), other.rat())}
}

// Max returns the larger of q and other.
func (q Quantity) Max(other Quantity) Quantity {
	if q.Cmp(other) >= 0 {
		return Quantity{value: new(big.Rat).Set(q.rat())}
	}
	return Quantity{value: new(big.Rat).Set(other.rat())}
}

// Cmp compares two quantities, returning -1, 0 or +1.
func (q Quantity) Cmp(other Quantity) int {
	return q.rat().Cmp(other.rat())
}

// Equal reports whether two quantities represent the same value
// ("1Gi" equals "1073741824").
func (q Quantity) Equal(other Quantity) bool {
	return q.Cmp(other) == 0
}

// String renders the exact value as an integer or a finite decimal when
// possible, otherwise as an exact fraction a/b.
func (q Quantity) String() string {
	r := q.rat()
	if r.IsInt() {
		return r.Num().String()
	}
	if denom, ok := finiteDenominator(r); ok {
		return decimalString(r, denom)
	}
	return r.RatString()
}

// hasExponent reports whether s uses scientific notation (which excludes any
// unit suffix, since suffixes do not contain digits or '+'/'-').
func hasExponent(s string) bool {
	idx := strings.IndexAny(s, "eE")
	if idx < 0 {
		return false
	}
	rest := s[idx+1:]
	rest = strings.TrimPrefix(rest, "+")
	rest = strings.TrimPrefix(rest, "-")
	return rest != "" && strings.Trim(rest, "0123456789") == ""
}

// splitNumberSuffix returns the index at which the suffix begins, or -1.
func splitNumberSuffix(s string) int {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' {
			return i
		}
	}
	return -1
}

func splitParts(s string, idx int) (string, string) {
	if idx < 0 {
		return s, ""
	}
	return s[:idx], s[idx:]
}

func suffixFactor(suffix string) (*big.Rat, bool) {
	switch suffix {
	// Binary (IEC) suffixes: 2^(10n).
	case "Ki":
		return binaryFactor(1), true
	case "Mi":
		return binaryFactor(2), true
	case "Gi":
		return binaryFactor(3), true
	case "Ti":
		return binaryFactor(4), true
	case "Pi":
		return binaryFactor(5), true
	case "Ei":
		return binaryFactor(6), true
	// Decimal SI suffixes.
	case "n":
		return decimalFactor(-9), true
	case "u", "U":
		return decimalFactor(-6), true
	case "m":
		return decimalFactor(-3), true
	case "k", "K":
		return decimalFactor(3), true
	case "M":
		return decimalFactor(6), true
	case "G":
		return decimalFactor(9), true
	case "T":
		return decimalFactor(12), true
	case "P":
		return decimalFactor(15), true
	case "E":
		return decimalFactor(18), true
	default:
		return nil, false
	}
}

func binaryFactor(n int) *big.Rat {
	base := big.NewInt(1024)
	pow := new(big.Int).Exp(base, big.NewInt(int64(n)), nil)
	return new(big.Rat).SetInt(pow)
}

func decimalFactor(exp int) *big.Rat {
	ten := big.NewInt(10)
	if exp >= 0 {
		pow := new(big.Int).Exp(ten, big.NewInt(int64(exp)), nil)
		return new(big.Rat).SetInt(pow)
	}
	pow := new(big.Int).Exp(ten, big.NewInt(int64(-exp)), nil)
	return new(big.Rat).SetFrac(big.NewInt(1), pow)
}

// finiteDenominator returns the denominator reduced to a power of ten when it
// contains only factors 2 and 5; such rationals have a finite decimal form.
func finiteDenominator(r *big.Rat) (denom *big.Int, ok bool) {
	d := new(big.Int).Set(r.Denom())
	two := big.NewInt(2)
	five := big.NewInt(5)
	twoCount := 0
	for new(big.Int).Mod(d, two).Sign() == 0 {
		d.Div(d, two)
		twoCount++
	}
	fiveCount := 0
	for new(big.Int).Mod(d, five).Sign() == 0 {
		d.Div(d, five)
		fiveCount++
	}
	if d.Cmp(big.NewInt(1)) != 0 {
		return nil, false
	}
	scale := twoCount
	if fiveCount > scale {
		scale = fiveCount
	}
	return new(big.Int).Exp(big.NewInt(10), big.NewInt(int64(scale)), nil), true
}

func decimalString(r *big.Rat, denom *big.Int) string {
	scaled := new(big.Int).Mul(r.Num(), new(big.Int).Quo(denom, r.Denom()))
	neg := scaled.Sign() < 0
	if neg {
		scaled.Neg(scaled)
	}
	digits := denom.String()
	scale := len(digits) - 1 // denom is 10^scale.
	intPart := new(big.Int).Quo(scaled, denom)
	fracPart := new(big.Int).Mod(scaled, denom)
	var b strings.Builder
	if neg {
		b.WriteByte('-')
	}
	b.WriteString(intPart.String())
	if fracPart.Sign() == 0 {
		return b.String()
	}
	frac := fmt.Sprintf("%0*d", scale, fracPart)
	frac = strings.TrimRight(frac, "0")
	b.WriteByte('.')
	b.WriteString(frac)
	return b.String()
}
