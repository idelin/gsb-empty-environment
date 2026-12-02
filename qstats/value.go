package qstats

import (
	"bytes"
	"fmt"
	"math"
	"math/big"
	"strconv"
	"strings"
)

// ValueKind is the coarse scalar category of a column. The statistics engine
// uses it to pick exact ordering and interpolation coordinates.
type ValueKind int

const (
	KindUnknown ValueKind = iota
	KindInt
	KindUint
	KindFloat
	KindString
	KindBool
	KindBytes
)

// KindOf reports the ValueKind of a sample scalar. nil is handled separately
// by the NULL accounting path.
func KindOf(v any) ValueKind {
	if v == nil {
		return KindUnknown
	}
	switch v.(type) {
	case int, int8, int16, int32, int64:
		return KindInt
	case uint, uint8, uint16, uint32, uint64, uintptr:
		return KindUint
	case float32, float64:
		return KindFloat
	case string:
		return KindString
	case bool:
		return KindBool
	case []byte:
		return KindBytes
	default:
		return KindUnknown
	}
}

// canonKey returns a collision-free, type-tagged string key for a scalar.
// It is used by the exact frequency maps, MCV indexes and HyperLogLog.
// Numeric widths of the same logical value share a canonical key.
func canonKey(v any) string {
	if v == nil {
		return "\x00null"
	}
	switch x := v.(type) {
	case string:
		return "\x01s" + x
	case []byte:
		return "\x02b" + string(x)
	case bool:
		if x {
			return "\x03b1"
		}
		return "\x03b0"
	case int:
		return "\x04i" + strconv.FormatInt(int64(x), 10)
	case int8:
		return "\x04i" + strconv.FormatInt(int64(x), 10)
	case int16:
		return "\x04i" + strconv.FormatInt(int64(x), 10)
	case int32:
		return "\x04i" + strconv.FormatInt(int64(x), 10)
	case int64:
		return "\x04i" + strconv.FormatInt(x, 10)
	case uint:
		return "\x05u" + strconv.FormatUint(uint64(x), 10)
	case uint8:
		return "\x05u" + strconv.FormatUint(uint64(x), 10)
	case uint16:
		return "\x05u" + strconv.FormatUint(uint64(x), 10)
	case uint32:
		return "\x05u" + strconv.FormatUint(uint64(x), 10)
	case uint64:
		return "\x05u" + strconv.FormatUint(x, 10)
	case uintptr:
		return "\x05u" + strconv.FormatUint(uint64(x), 10)
	case float32:
		return "\x06f" + strconv.FormatUint(math.Float64bits(float64(x)), 16)
	case float64:
		return "\x06f" + strconv.FormatUint(math.Float64bits(x), 16)
	default:
		return "\x0f?" + fmt.Sprintf("%T:%v", v, v)
	}
}

// compositeKey builds an unambiguous key for a tuple of column values.
func compositeKey(values []any) string {
	var b strings.Builder
	for _, v := range values {
		k := canonKey(v)
		b.WriteString(strconv.Itoa(len(k)))
		b.WriteByte(':')
		b.WriteString(k)
	}
	return b.String()
}

func toInt64(v any) int64 {
	switch x := v.(type) {
	case int:
		return int64(x)
	case int8:
		return int64(x)
	case int16:
		return int64(x)
	case int32:
		return int64(x)
	case int64:
		return x
	case uint:
		return int64(x)
	case uint8:
		return int64(x)
	case uint16:
		return int64(x)
	case uint32:
		return int64(x)
	case uint64:
		return int64(x)
	case uintptr:
		return int64(x)
	case float32:
		return int64(x)
	case float64:
		return int64(x)
	}
	return 0
}

func toUint64(v any) uint64 {
	switch x := v.(type) {
	case uint:
		return uint64(x)
	case uint8:
		return uint64(x)
	case uint16:
		return uint64(x)
	case uint32:
		return uint64(x)
	case uint64:
		return x
	case uintptr:
		return uint64(x)
	case int:
		return uint64(x)
	case int8:
		return uint64(x)
	case int16:
		return uint64(x)
	case int32:
		return uint64(x)
	case int64:
		return uint64(x)
	}
	return 0
}

func toFloat64(v any) float64 {
	switch x := v.(type) {
	case float32:
		return float64(x)
	case float64:
		return x
	case int:
		return float64(x)
	case int8:
		return float64(x)
	case int16:
		return float64(x)
	case int32:
		return float64(x)
	case int64:
		return float64(x)
	case uint:
		return float64(x)
	case uint8:
		return float64(x)
	case uint16:
		return float64(x)
	case uint32:
		return float64(x)
	case uint64:
		return float64(x)
	case uintptr:
		return float64(x)
	}
	return math.NaN()
}

func isNumericKind(k ValueKind) bool {
	return k == KindInt || k == KindUint || k == KindFloat
}

// asBigInt returns the exact integer value when v is an integer scalar.
func asBigInt(v any) (*big.Int, bool) {
	switch x := v.(type) {
	case int:
		return big.NewInt(int64(x)), true
	case int8:
		return big.NewInt(int64(x)), true
	case int16:
		return big.NewInt(int64(x)), true
	case int32:
		return big.NewInt(int64(x)), true
	case int64:
		return big.NewInt(x), true
	case uint:
		return new(big.Int).SetUint64(uint64(x)), true
	case uint8:
		return new(big.Int).SetUint64(uint64(x)), true
	case uint16:
		return new(big.Int).SetUint64(uint64(x)), true
	case uint32:
		return new(big.Int).SetUint64(uint64(x)), true
	case uint64:
		return new(big.Int).SetUint64(x), true
	case uintptr:
		return new(big.Int).SetUint64(uint64(x)), true
	}
	return nil, false
}

func cmpFloat(a, b float64) int {
	switch {
	case a < b:
		return -1
	case a > b:
		return 1
	default:
		return 0
	}
}

// compareValues orders two non-nil scalars. Numeric cross-type comparisons
// are supported (e.g. int64 column against a float64 literal). Values of
// unrelated categories are ordered by a stable category rank so histogram
// construction remains deterministic.
func compareValues(a, b any) int {
	ka, kb := KindOf(a), KindOf(b)
	if isNumericKind(ka) && isNumericKind(kb) {
		ai, aInt := asBigInt(a)
		bi, bInt := asBigInt(b)
		if aInt && bInt {
			return ai.Cmp(bi)
		}
		return cmpFloat(toFloat64(a), toFloat64(b))
	}
	if ka != kb {
		return cmpInt(rankKind(ka), rankKind(kb))
	}
	switch ka {
	case KindString:
		return strings.Compare(a.(string), b.(string))
	case KindBytes:
		return bytes.Compare(a.([]byte), b.([]byte))
	case KindBool:
		ab, bb := a.(bool), b.(bool)
		if ab == bb {
			return 0
		}
		if !ab {
			return -1
		}
		return 1
	default:
		return strings.Compare(fmt.Sprint(a), fmt.Sprint(b))
	}
}

func cmpInt(a, b int) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

func rankKind(k ValueKind) int {
	switch k {
	case KindBool:
		return 0
	case KindInt, KindUint, KindFloat:
		return 1
	case KindString:
		return 2
	case KindBytes:
		return 3
	default:
		return 4
	}
}

// valuesEqual reports null-safe-by-caller equality of two non-nil scalars.
func valuesEqual(a, b any) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	return compareValues(a, b) == 0
}

// numericCoordinate maps a scalar to a float coordinate used by linear
// interpolation over numeric domains.
func numericCoordinate(v any) (float64, bool) {
	k := KindOf(v)
	if isNumericKind(k) {
		return toFloat64(v), true
	}
	if k == KindBool {
		if v.(bool) {
			return 1, true
		}
		return 0, true
	}
	return 0, false
}

// stringBigCoord encodes a string/[]byte as a fixed-width big integer so
// lexicographic order becomes a linear coordinate. Width is the maximum of
// the supplied values to keep the interpolation ratio well defined.
func stringBigCoord(s string, width int) *big.Int {
	buf := make([]byte, width)
	if len(s) <= width {
		copy(buf[width-len(s):], []byte(s))
	} else {
		copy(buf, []byte(s)[:width])
	}
	return new(big.Int).SetBytes(buf)
}

// linearPosition returns the clamped position of x inside [lo, hi] as a
// fraction in [0,1]. It is the core cross-bucket linear interpolation
// primitive. Numeric domains use float coordinates; lexicographic domains
// use exact big-integer byte coordinates.
func linearPosition(lo, hi, x any) float64 {
	if lo == nil || hi == nil {
		return 0
	}
	if cl, ok := numericCoordinate(lo); ok {
		ch, _ := numericCoordinate(hi)
		cx, _ := numericCoordinate(x)
		if ch == cl {
			if valuesEqual(x, lo) {
				return 1
			}
			return 0.5
		}
		pos := (cx - cl) / (ch - cl)
		return clamp01(pos)
	}
	ls, lok := lo.(string)
	hs, hok := hi.(string)
	xs, xok := x.(string)
	if lok && hok && xok {
		width := len(ls)
		if len(hs) > width {
			width = len(hs)
		}
		if len(xs) > width {
			width = len(xs)
		}
		ln := stringBigCoord(ls, width)
		hn := stringBigCoord(hs, width)
		xn := stringBigCoord(xs, width)
		den := new(big.Int).Sub(hn, ln)
		if den.Sign() == 0 {
			if ls == xs {
				return 1
			}
			return 0.5
		}
		num := new(big.Int).Sub(xn, ln)
		q, _ := new(big.Float).Quo(new(big.Float).SetInt(num), new(big.Float).SetInt(den)).Float64()
		return clamp01(q)
	}
	return 0.5
}

// domainDistance returns a monotone scalar length between two ordered values
// in the same domain.
func domainDistance(a, b any) float64 {
	if ca, ok := numericCoordinate(a); ok {
		cb, _ := numericCoordinate(b)
		return math.Abs(cb - ca)
	}
	as, aok := a.(string)
	bs, bok := b.(string)
	if aok && bok {
		width := len(as)
		if len(bs) > width {
			width = len(bs)
		}
		an := stringBigCoord(as, width)
		bn := stringBigCoord(bs, width)
		d := new(big.Int).Sub(bn, an)
		if d.Sign() < 0 {
			d.Neg(d)
		}
		f, _ := new(big.Float).SetInt(d).Float64()
		return f
	}
	return 1
}

func clamp01(x float64) float64 {
	if math.IsNaN(x) {
		return 0
	}
	if x < 0 {
		return 0
	}
	if x > 1 {
		return 1
	}
	return x
}

func clampRange(x, lo, hi float64) float64 {
	if math.IsNaN(x) {
		return lo
	}
	if x < lo {
		return lo
	}
	if x > hi {
		return hi
	}
	return x
}
