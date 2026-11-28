package iceberg

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"math"
	"strconv"
	"strings"
	"time"
)

// FieldID is the stable identity of a column. Iceberg resolves every file
// against field IDs, never against column names.
type FieldID = int

// SchemaID identifies a schema version registered in table metadata.
type SchemaID = int

// SpecID identifies a partition spec version registered in table metadata.
type SpecID = int

// Kind is an Iceberg primitive type kind.
type Kind string

const (
	KindBoolean     Kind = "boolean"
	KindInt         Kind = "int"
	KindLong        Kind = "long"
	KindFloat       Kind = "float"
	KindDouble      Kind = "double"
	KindDecimal     Kind = "decimal"
	KindDate        Kind = "date"
	KindTime        Kind = "time"
	KindTimestamp   Kind = "timestamp"
	KindTimestamptz Kind = "timestamptz"
	KindString      Kind = "string"
	KindUUID        Kind = "uuid"
	KindFixed       Kind = "fixed"
	KindBinary      Kind = "binary"
)

// Type is a primitive Iceberg type. Decimal carries Precision and Scale;
// fixed carries Precision as its byte width.
type Type struct {
	Kind      Kind `json:"kind"`
	Precision int  `json:"precision,omitempty"`
	Scale     int  `json:"scale,omitempty"`
}

func BooleanType() Type     { return Type{Kind: KindBoolean} }
func IntType() Type         { return Type{Kind: KindInt} }
func LongType() Type        { return Type{Kind: KindLong} }
func FloatType() Type       { return Type{Kind: KindFloat} }
func DoubleType() Type      { return Type{Kind: KindDouble} }
func DateType() Type        { return Type{Kind: KindDate} }
func TimeType() Type        { return Type{Kind: KindTime} }
func TimestampType() Type   { return Type{Kind: KindTimestamp} }
func TimestamptzType() Type { return Type{Kind: KindTimestamptz} }
func StringType() Type      { return Type{Kind: KindString} }
func UUIDType() Type        { return Type{Kind: KindUUID} }
func BinaryType() Type      { return Type{Kind: KindBinary} }
func DecimalType(precision, scale int) Type {
	return Type{Kind: KindDecimal, Precision: precision, Scale: scale}
}
func FixedType(width int) Type { return Type{Kind: KindFixed, Precision: width} }

func (t Type) String() string {
	switch t.Kind {
	case KindDecimal:
		return fmt.Sprintf("decimal(%d,%d)", t.Precision, t.Scale)
	case KindFixed:
		return fmt.Sprintf("fixed(%d)", t.Precision)
	default:
		return string(t.Kind)
	}
}

// Validate reports whether t is a well-formed primitive type.
func (t Type) Validate() error {
	switch t.Kind {
	case KindBoolean, KindInt, KindLong, KindFloat, KindDouble, KindDate,
		KindTime, KindTimestamp, KindTimestamptz, KindString, KindUUID, KindBinary:
		return nil
	case KindDecimal:
		if t.Precision <= 0 || t.Scale < 0 || t.Scale > t.Precision {
			return fmt.Errorf("iceberg: invalid decimal(%d,%d)", t.Precision, t.Scale)
		}
		return nil
	case KindFixed:
		if t.Precision <= 0 {
			return fmt.Errorf("iceberg: invalid fixed width %d", t.Precision)
		}
		return nil
	default:
		return fmt.Errorf("iceberg: unknown type kind %q", t.Kind)
	}
}

func (t Type) boolean() bool { return t.Kind == KindBoolean }
func (t Type) integral() bool {
	return t.Kind == KindInt || t.Kind == KindLong || t.Kind == KindDate ||
		t.Kind == KindTime || t.Kind == KindTimestamp || t.Kind == KindTimestamptz
}
func (t Type) floating() bool { return t.Kind == KindFloat || t.Kind == KindDouble }
func (t Type) timestampLike() bool {
	return t.Kind == KindTimestamp || t.Kind == KindTimestamptz
}

// NormalizeValue coerces common Go representations into the canonical value
// representation used by this package:
//
//	boolean                       bool
//	int                           int32
//	long                          int64
//	float                         float32
//	double                        float64
//	date                          int32 days since Unix epoch
//	time                          int64 microseconds since midnight
//	timestamp/timestamptz         int64 microseconds since Unix epoch (UTC)
//	string/uuid                   string
//	binary/fixed                  []byte
//	decimal                       string (canonical decimal text)
func NormalizeValue(t Type, v any) (any, error) {
	if v == nil {
		return nil, nil
	}
	if err := t.Validate(); err != nil {
		return nil, err
	}
	switch t.Kind {
	case KindBoolean:
		b, ok := v.(bool)
		if !ok {
			return nil, fmt.Errorf("iceberg: %v is not a boolean", v)
		}
		return b, nil
	case KindInt:
		n, err := toInt64(v)
		if err != nil || n < math.MinInt32 || n > math.MaxInt32 {
			return nil, fmt.Errorf("iceberg: %v is not a 32-bit integer", v)
		}
		return int32(n), nil
	case KindLong:
		n, err := toInt64(v)
		if err != nil {
			return nil, fmt.Errorf("iceberg: %v is not a 64-bit integer", v)
		}
		return n, nil
	case KindFloat:
		f, err := toFloat64(v)
		if err != nil {
			return nil, fmt.Errorf("iceberg: %v is not a float", v)
		}
		return float32(f), nil
	case KindDouble:
		f, err := toFloat64(v)
		if err != nil {
			return nil, fmt.Errorf("iceberg: %v is not a double", v)
		}
		return f, nil
	case KindDate:
		switch x := v.(type) {
		case time.Time:
			return int32(floorDiv(x.UTC().Unix(), 86400)), nil
		case string:
			d, err := time.Parse("2006-01-02", x)
			if err != nil {
				return nil, fmt.Errorf("iceberg: invalid date %q: %w", x, err)
			}
			return int32(d.UTC().Unix() / 86400), nil
		default:
			n, err := toInt64(v)
			if err != nil || n < math.MinInt32 || n > math.MaxInt32 {
				return nil, fmt.Errorf("iceberg: %v is not a date", v)
			}
			return int32(n), nil
		}
	case KindTime:
		switch x := v.(type) {
		case time.Time:
			return int64(x.Hour())*3600e6 + int64(x.Minute())*60e6 +
				int64(x.Second())*1e6 + int64(x.Nanosecond())/1000, nil
		case string:
			tm, err := time.Parse("15:04:05.999999999", x)
			if err != nil {
				return nil, fmt.Errorf("iceberg: invalid time %q: %w", x, err)
			}
			return int64(tm.Hour())*3600e6 + int64(tm.Minute())*60e6 +
				int64(tm.Second())*1e6 + int64(tm.Nanosecond())/1000, nil
		default:
			n, err := toInt64(v)
			if err != nil {
				return nil, fmt.Errorf("iceberg: %v is not a time", v)
			}
			return n, nil
		}
	case KindTimestamp, KindTimestamptz:
		switch x := v.(type) {
		case time.Time:
			return x.UTC().UnixMicro(), nil
		case string:
			tm, err := time.Parse(time.RFC3339Nano, x)
			if err != nil {
				return nil, fmt.Errorf("iceberg: invalid timestamp %q: %w", x, err)
			}
			return tm.UTC().UnixMicro(), nil
		default:
			n, err := toInt64(v)
			if err != nil {
				return nil, fmt.Errorf("iceberg: %v is not a timestamp", v)
			}
			return n, nil
		}
	case KindString, KindUUID:
		s, ok := v.(string)
		if !ok {
			return nil, fmt.Errorf("iceberg: %v is not a string", v)
		}
		return s, nil
	case KindBinary, KindFixed:
		switch x := v.(type) {
		case []byte:
			return append([]byte(nil), x...), nil
		case string:
			return []byte(x), nil
		default:
			return nil, fmt.Errorf("iceberg: %v is not binary", v)
		}
	case KindDecimal:
		switch x := v.(type) {
		case string:
			return x, nil
		case fmt.Stringer:
			return x.String(), nil
		default:
			return fmt.Sprint(v), nil
		}
	default:
		return nil, fmt.Errorf("iceberg: unknown type %s", t)
	}
}

func toInt64(v any) (int64, error) {
	switch x := v.(type) {
	case int:
		return int64(x), nil
	case int8:
		return int64(x), nil
	case int16:
		return int64(x), nil
	case int32:
		return int64(x), nil
	case int64:
		return x, nil
	case uint:
		if uint64(x) > math.MaxInt64 {
			return 0, fmt.Errorf("overflow")
		}
		return int64(x), nil
	case uint32:
		return int64(x), nil
	case uint64:
		if x > math.MaxInt64 {
			return 0, fmt.Errorf("overflow")
		}
		return int64(x), nil
	case float32:
		return int64(x), nil
	case float64:
		return int64(x), nil
	case string:
		return strconv.ParseInt(strings.TrimSpace(x), 10, 64)
	default:
		return 0, fmt.Errorf("not an integer: %T", v)
	}
}

func toFloat64(v any) (float64, error) {
	switch x := v.(type) {
	case float32:
		return float64(x), nil
	case float64:
		return x, nil
	case int:
		return float64(x), nil
	case int32:
		return float64(x), nil
	case int64:
		return float64(x), nil
	case string:
		return strconv.ParseFloat(strings.TrimSpace(x), 64)
	default:
		return 0, fmt.Errorf("not a number: %T", v)
	}
}

// CompareValues compares two non-null values of type t.
func CompareValues(t Type, a, b any) (int, error) {
	na, err := NormalizeValue(t, a)
	if err != nil {
		return 0, err
	}
	nb, err := NormalizeValue(t, b)
	if err != nil {
		return 0, err
	}
	if na == nil || nb == nil {
		return 0, fmt.Errorf("iceberg: cannot compare null values")
	}
	switch t.Kind {
	case KindBoolean:
		x, y := na.(bool), nb.(bool)
		if x == y {
			return 0, nil
		}
		if !x {
			return -1, nil
		}
		return 1, nil
	case KindInt:
		return cmpOrdered(na.(int32), nb.(int32)), nil
	case KindLong, KindTime, KindTimestamp, KindTimestamptz:
		return cmpOrdered(na.(int64), nb.(int64)), nil
	case KindDate:
		return cmpOrdered(na.(int32), nb.(int32)), nil
	case KindFloat:
		return cmpFloat(float64(na.(float32)), float64(nb.(float32))), nil
	case KindDouble:
		return cmpFloat(na.(float64), nb.(float64)), nil
	case KindString, KindUUID:
		return strings.Compare(na.(string), nb.(string)), nil
	case KindBinary, KindFixed:
		return bytes.Compare(na.([]byte), nb.([]byte)), nil
	case KindDecimal:
		return compareDecimalText(na.(string), nb.(string))
	default:
		return 0, fmt.Errorf("iceberg: unsupported type %s", t)
	}
}

func cmpOrdered[T ~int32 | ~int64](a, b T) int {
	switch {
	case a < b:
		return -1
	case a > b:
		return 1
	default:
		return 0
	}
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

// compareDecimalText compares decimal strings without a decimal library.
func compareDecimalText(a, b string) (int, error) {
	sa, ia, fa := splitDecimal(a)
	sb, ib, fb := splitDecimal(b)
	if sa != sb {
		if sa < 0 {
			return -1, nil
		}
		return 1, nil
	}
	ia = strings.TrimLeft(ia, "0")
	ib = strings.TrimLeft(ib, "0")
	if ia == "" {
		ia = "0"
	}
	if ib == "" {
		ib = "0"
	}
	if len(ia) != len(ib) {
		if len(ia) < len(ib) {
			return -sa, nil
		}
		return sa, nil
	}
	if c := strings.Compare(ia, ib); c != 0 {
		return c * sa, nil
	}
	n := len(fa)
	if len(fb) > n {
		n = len(fb)
	}
	fa += strings.Repeat("0", n-len(fa))
	fb += strings.Repeat("0", n-len(fb))
	return strings.Compare(fa, fb) * sa, nil
}

func splitDecimal(s string) (sign int, integer, fraction string) {
	s = strings.TrimSpace(s)
	sign = 1
	if strings.HasPrefix(s, "-") {
		sign = -1
		s = s[1:]
	} else if strings.HasPrefix(s, "+") {
		s = s[1:]
	}
	parts := strings.SplitN(s, ".", 2)
	integer = parts[0]
	if len(parts) == 2 {
		fraction = parts[1]
	}
	return sign, integer, fraction
}

// murmur3_32 implements Iceberg's bucket hash. The seed is zero and the
// result is reduced with a positive modulo by the bucket transform.
func murmur3_32(data []byte, seed uint32) uint32 {
	const (
		c1 = 0xcc9e2d51
		c2 = 0x1b873593
	)
	h := seed
	nblocks := len(data) / 4
	for i := 0; i < nblocks; i++ {
		k := binary.LittleEndian.Uint32(data[i*4:])
		k *= c1
		k = (k << 15) | (k >> 17)
		k *= c2
		h ^= k
		h = (h << 13) | (h >> 19)
		h = h*5 + 0xe6546b64
	}
	var k uint32
	tail := data[nblocks*4:]
	switch len(tail) {
	case 3:
		k ^= uint32(tail[2]) << 16
		fallthrough
	case 2:
		k ^= uint32(tail[1]) << 8
		fallthrough
	case 1:
		k ^= uint32(tail[0])
		k *= c1
		k = (k << 15) | (k >> 17)
		k *= c2
		h ^= k
	}
	h ^= uint32(len(data))
	h ^= h >> 16
	h *= 0x85ebca6b
	h ^= h >> 13
	h *= 0xc2b2ae35
	h ^= h >> 16
	return h
}
