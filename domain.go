// Package dynamicfilter provides a small, dependency-free implementation of
// Trino-style dynamic filtering for distributed hash joins.
//
// Domains are immutable value objects. Every operation returns a new value and
// never mutates its receiver. A Domain describes the non-null values separately
// from its NULL allowance, so equality filters can exclude NULL while
// IS NOT DISTINCT FROM filters can retain it.
package dynamicfilter

import (
	"fmt"
	"math"
	"sort"
	"strings"
)

// ValueKind is the logical type of a Value.
type ValueKind uint8

const (
	// KindNull is the kind of a NULL value. The zero Value is NULL.
	KindNull ValueKind = iota
	KindInt64
	KindFloat64
	KindString
)

// Common aliases used by callers that prefer Type* names.
const (
	TypeNull    = KindNull
	TypeInt64   = KindInt64
	TypeFloat64 = KindFloat64
	TypeString  = KindString

	NullKind    = KindNull
	Int64Kind   = KindInt64
	Float64Kind = KindFloat64
	StringKind  = KindString
)

// Value is a dynamically typed scalar. Only the field selected by Kind is
// meaningful.
type Value struct {
	Kind    ValueKind
	Int64   int64
	Float64 float64
	String  string
}

// Null returns a NULL value.
func Null() Value { return Value{Kind: KindNull} }

// Int64 returns an Int64 value.
func Int64(v int64) Value { return Value{Kind: KindInt64, Int64: v} }

// Float64 returns a Float64 value.
func Float64(v float64) Value { return Value{Kind: KindFloat64, Float64: v} }

// String returns a String value.
func String(v string) Value { return Value{Kind: KindString, String: v} }

// Aliases for callers that prefer explicit Value suffixes.
func NullValue() Value             { return Null() }
func Int64Value(v int64) Value     { return Int64(v) }
func Float64Value(v float64) Value { return Float64(v) }
func StringValue(v string) Value   { return String(v) }

// IsNull reports whether v is NULL.
func (v Value) IsNull() bool { return v.Kind == KindNull }

// Equal reports whether two values are logically equal. All NaN values compare
// equal for domain purposes.
func (v Value) Equal(other Value) bool {
	if v.IsNull() || other.IsNull() {
		return v.IsNull() && other.IsNull()
	}
	if v.Kind != other.Kind {
		return false
	}
	return compareNonNull(v.normalized(), other.normalized()) == 0
}

func (v Value) normalized() Value {
	if v.Kind == KindFloat64 {
		if v.Float64 == 0 {
			v.Float64 = 0
		}
		if math.IsNaN(v.Float64) {
			v.Float64 = math.NaN()
		}
	}
	return v
}

func (v Value) validNonNull() bool {
	switch v.Kind {
	case KindInt64, KindFloat64, KindString:
		return true
	default:
		return false
	}
}

// CompareValues compares two non-NULL values of the same kind. Float NaNs
// compare equal to each other and greater than every non-NaN value. Positive
// and negative zero compare equal.
func CompareValues(a, b Value) (int, error) {
	if a.IsNull() || b.IsNull() {
		return 0, fmt.Errorf("dynamicfilter: cannot order NULL values")
	}
	if a.Kind != b.Kind {
		return 0, fmt.Errorf("dynamicfilter: cannot compare %s with %s", a.Kind, b.Kind)
	}
	return compareNonNull(a.normalized(), b.normalized()), nil
}

func compareNonNull(a, b Value) int {
	switch a.Kind {
	case KindInt64:
		switch {
		case a.Int64 < b.Int64:
			return -1
		case a.Int64 > b.Int64:
			return 1
		default:
			return 0
		}
	case KindFloat64:
		aNaN, bNaN := math.IsNaN(a.Float64), math.IsNaN(b.Float64)
		switch {
		case aNaN && bNaN:
			return 0
		case aNaN:
			return 1
		case bNaN:
			return -1
		case a.Float64 < b.Float64:
			return -1
		case a.Float64 > b.Float64:
			return 1
		default:
			return 0
		}
	case KindString:
		return strings.Compare(a.String, b.String)
	default:
		return 0
	}
}

// String implements fmt.Stringer.
func (k ValueKind) String() string {
	switch k {
	case KindNull:
		return "null"
	case KindInt64:
		return "bigint"
	case KindFloat64:
		return "double"
	case KindString:
		return "varchar"
	default:
		return fmt.Sprintf("ValueKind(%d)", uint8(k))
	}
}

func formatValue(v Value) string {
	switch v.Kind {
	case KindNull:
		return "NULL"
	case KindInt64:
		return fmt.Sprintf("%d", v.Int64)
	case KindFloat64:
		return fmt.Sprintf("%g", v.Float64)
	case KindString:
		return fmt.Sprintf("%q", v.String)
	default:
		return fmt.Sprintf("Value(%d)", uint8(v.Kind))
	}
}

// Bound is one endpoint of a Range. An unbounded endpoint ignores Value and
// Inclusive.
type Bound struct {
	Value     Value
	Unbounded bool
	Inclusive bool
}

// Unbounded returns an unbounded endpoint.
func Unbounded() Bound { return Bound{Unbounded: true} }

// LowerBound returns a finite lower endpoint.
func LowerBound(v Value, inclusive bool) Bound {
	return Bound{Value: v, Inclusive: inclusive}
}

// UpperBound returns a finite upper endpoint.
func UpperBound(v Value, inclusive bool) Bound {
	return Bound{Value: v, Inclusive: inclusive}
}

// Range is a contiguous interval of non-NULL values.
type Range struct {
	Low  Bound
	High Bound
}

// RangeBetween returns [low, high], (low, high], [low, high), or (low, high).
func RangeBetween(low, high Value, lowInclusive, highInclusive bool) Range {
	return Range{
		Low:  LowerBound(low, lowInclusive),
		High: UpperBound(high, highInclusive),
	}
}

// PointRange returns the singleton range [v, v].
func PointRange(v Value) Range { return RangeBetween(v, v, true, true) }

// RangeAtLeast returns [v, +inf) or (v, +inf).
func RangeAtLeast(v Value, inclusive bool) Range {
	return Range{Low: LowerBound(v, inclusive), High: Unbounded()}
}

// RangeAtMost returns (-inf, v] or (-inf, v).
func RangeAtMost(v Value, inclusive bool) Range {
	return Range{Low: Unbounded(), High: UpperBound(v, inclusive)}
}

// UnboundedRange returns (-inf, +inf).
func UnboundedRange() Range { return Range{Low: Unbounded(), High: Unbounded()} }

func validateRange(r Range) error {
	if r.Low.Unbounded && r.High.Unbounded {
		return nil
	}
	if !r.Low.Unbounded {
		if !r.Low.Value.validNonNull() {
			return fmt.Errorf("dynamicfilter: invalid lower bound value")
		}
	}
	if !r.High.Unbounded {
		if !r.High.Value.validNonNull() {
			return fmt.Errorf("dynamicfilter: invalid upper bound value")
		}
	}
	if !r.Low.Unbounded && !r.High.Unbounded {
		if r.Low.Value.Kind != r.High.Value.Kind {
			return fmt.Errorf("dynamicfilter: range endpoints have different types")
		}
		cmp := compareNonNull(r.Low.Value.normalized(), r.High.Value.normalized())
		if cmp > 0 || (cmp == 0 && (!r.Low.Inclusive || !r.High.Inclusive)) {
			return fmt.Errorf("dynamicfilter: empty or inverted range")
		}
	}
	return nil
}

func rangeType(r Range) ValueKind {
	if !r.Low.Unbounded {
		return r.Low.Value.Kind
	}
	if !r.High.Unbounded {
		return r.High.Value.Kind
	}
	return KindNull
}

func rangeContains(r Range, v Value) bool {
	if v.IsNull() {
		return false
	}
	if !r.Low.Unbounded {
		if v.Kind != r.Low.Value.Kind {
			return false
		}
		cmp := compareNonNull(v.normalized(), r.Low.Value.normalized())
		if cmp < 0 || (cmp == 0 && !r.Low.Inclusive) {
			return false
		}
	}
	if !r.High.Unbounded {
		if v.Kind != r.High.Value.Kind {
			return false
		}
		cmp := compareNonNull(v.normalized(), r.High.Value.normalized())
		if cmp > 0 || (cmp == 0 && !r.High.Inclusive) {
			return false
		}
	}
	return true
}

// DomainKind identifies the representation used by a Domain.
type DomainKind uint8

const (
	DomainNone DomainKind = iota
	DomainAll
	DomainDiscrete
	DomainRanges
)

// String implements fmt.Stringer.
func (k DomainKind) String() string {
	switch k {
	case DomainNone:
		return "NONE"
	case DomainAll:
		return "ALL"
	case DomainDiscrete:
		return "DISCRETE"
	case DomainRanges:
		return "RANGES"
	default:
		return fmt.Sprintf("DomainKind(%d)", uint8(k))
	}
}

// Domain is an immutable set of values of one ValueKind. NULL is represented
// by nullAllowed rather than by a value in values or ranges.
type Domain struct {
	kind        DomainKind
	typ         ValueKind
	nullAllowed bool
	values      []Value
	ranges      []Range
}

// None returns the empty domain.
func None(typ ValueKind) Domain { return Domain{kind: DomainNone, typ: typ} }

// Empty is an alias for None.
func Empty(typ ValueKind) Domain { return None(typ) }

// All returns a domain containing every value of typ, including NULL.
func All(typ ValueKind) Domain {
	return Domain{kind: DomainAll, typ: typ, nullAllowed: true}
}

// AllNonNull returns every non-NULL value of typ.
func AllNonNull(typ ValueKind) Domain {
	return Domain{kind: DomainRanges, typ: typ, ranges: []Range{UnboundedRange()}}
}

// NullOnly returns a domain containing only NULL.
func NullOnly(typ ValueKind) Domain {
	return Domain{kind: DomainDiscrete, typ: typ, nullAllowed: true}
}

// NewDiscreteSet constructs a sorted, deduplicated discrete domain from the
// supplied values. NULL values set the NULL allowance.
func NewDiscreteSet(typ ValueKind, values ...Value) (Domain, error) {
	if typ == KindNull {
		for _, v := range values {
			if !v.IsNull() {
				typ = v.Kind
				break
			}
		}
	}
	if typ == KindNull {
		typ = KindNull
	}
	seen := make(map[valueKey]struct{}, len(values))
	out := make([]Value, 0, len(values))
	nullAllowed := false
	for _, raw := range values {
		if raw.IsNull() {
			nullAllowed = true
			continue
		}
		if !raw.validNonNull() {
			return Domain{}, fmt.Errorf("dynamicfilter: invalid discrete value")
		}
		if raw.Kind != typ {
			return Domain{}, fmt.Errorf("dynamicfilter: discrete value %s does not match domain type %s", raw.Kind, typ)
		}
		v := raw.normalized()
		key := makeValueKey(v)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, v)
	}
	sort.Slice(out, func(i, j int) bool { return compareNonNull(out[i], out[j]) < 0 })
	if len(out) == 0 && !nullAllowed {
		return None(typ), nil
	}
	return Domain{
		kind:        DomainDiscrete,
		typ:         typ,
		nullAllowed: nullAllowed,
		values:      out,
	}, nil
}

// Discrete is the panic-on-invalid convenience form of NewDiscreteSet.
func Discrete(typ ValueKind, values ...Value) Domain {
	d, err := NewDiscreteSet(typ, values...)
	if err != nil {
		panic(err)
	}
	return d
}

// NewRangeSet constructs a normalized range domain. Ranges are sorted and
// merged; overlapping inputs are accepted.
func NewRangeSet(typ ValueKind, ranges ...Range) (Domain, error) {
	if len(ranges) == 0 {
		return None(typ), nil
	}
	for _, r := range ranges {
		if err := validateRange(r); err != nil {
			return Domain{}, err
		}
		if typ == KindNull {
			typ = rangeType(r)
		}
		if rangeType(r) != KindNull && rangeType(r) != typ {
			return Domain{}, fmt.Errorf("dynamicfilter: range type %s does not match domain type %s", rangeType(r), typ)
		}
	}
	normalized, ok := normalizeRanges(ranges)
	if !ok {
		return None(typ), nil
	}
	return Domain{
		kind:   DomainRanges,
		typ:    typ,
		ranges: normalized,
	}, nil
}

// RangeSet is the panic-on-invalid convenience form of NewRangeSet.
func RangeSet(typ ValueKind, ranges ...Range) Domain {
	d, err := NewRangeSet(typ, ranges...)
	if err != nil {
		panic(err)
	}
	return d
}

// Kind returns the Domain's representation.
func (d Domain) Kind() DomainKind { return d.kind }

// ValueType returns the domain's logical type.
func (d Domain) ValueType() ValueKind { return d.typ }

// AllowsNull reports whether NULL belongs to the domain.
func (d Domain) AllowsNull() bool {
	if d.IsNone() {
		return false
	}
	return d.nullAllowed
}

// IsNone reports whether the domain is empty.
func (d Domain) IsNone() bool {
	if d.kind == DomainNone {
		return true
	}
	if d.nullAllowed {
		return false
	}
	switch d.kind {
	case DomainAll:
		return false
	case DomainDiscrete:
		return len(d.values) == 0
	case DomainRanges:
		return len(d.ranges) == 0
	default:
		return true
	}
}

// IsEmpty is an alias for IsNone.
func (d Domain) IsEmpty() bool { return d.IsNone() }

// IsAll reports whether every value, including NULL, is allowed.
func (d Domain) IsAll() bool {
	if d.kind == DomainAll {
		return true
	}
	return d.nullAllowed && d.isAllNonNull()
}

func (d Domain) isAllNonNull() bool {
	if d.kind != DomainRanges || len(d.ranges) != 1 {
		return false
	}
	r := d.ranges[0]
	return r.Low.Unbounded && r.High.Unbounded
}

// HasNonNull reports whether the domain allows at least one non-NULL value.
func (d Domain) HasNonNull() bool {
	switch d.kind {
	case DomainAll:
		return true
	case DomainDiscrete:
		return len(d.values) > 0
	case DomainRanges:
		return len(d.ranges) > 0
	default:
		return false
	}
}

// IsNullOnly reports whether NULL is the only allowed value.
func (d Domain) IsNullOnly() bool {
	return !d.IsNone() && d.nullAllowed && !d.HasNonNull()
}

// Values returns a copy of the non-NULL discrete values.
func (d Domain) Values() []Value {
	out := make([]Value, len(d.values))
	copy(out, d.values)
	return out
}

// Ranges returns a copy of the normalized non-NULL ranges.
func (d Domain) Ranges() []Range {
	out := make([]Range, len(d.ranges))
	copy(out, d.ranges)
	return out
}

// Contains reports whether v belongs to the domain.
func (d Domain) Contains(v Value) bool {
	if d.IsNone() {
		return false
	}
	if v.IsNull() {
		return d.nullAllowed
	}
	if !v.validNonNull() || (d.typ != KindNull && v.Kind != d.typ) {
		return false
	}
	if d.kind == DomainAll {
		return true
	}
	switch d.kind {
	case DomainDiscrete:
		return d.containsDiscrete(v)
	case DomainRanges:
		for _, r := range d.ranges {
			if rangeContains(r, v) {
				return true
			}
		}
	}
	return false
}

func (d Domain) containsDiscrete(v Value) bool {
	v = v.normalized()
	i := sort.Search(len(d.values), func(i int) bool {
		return compareNonNull(d.values[i], v) >= 0
	})
	return i < len(d.values) && compareNonNull(d.values[i], v) == 0
}

// WithoutNull returns a copy that permits only non-NULL values.
func (d Domain) WithoutNull() Domain {
	if d.IsNone() || !d.nullAllowed {
		return d
	}
	out := d
	out.nullAllowed = false
	if out.kind == DomainAll {
		out.kind = DomainRanges
		out.ranges = []Range{UnboundedRange()}
	}
	if out.IsNone() {
		return None(d.typ)
	}
	return out
}

// WithNull returns a copy with the NULL allowance set to allowed.
func (d Domain) WithNull(allowed bool) Domain {
	if d.IsNone() {
		if !allowed {
			return d
		}
		return NullOnly(d.typ)
	}
	out := d
	out.nullAllowed = allowed
	if out.IsAll() {
		return All(d.typ)
	}
	return out
}

// Union returns the set union of d and other. If the types differ, the result
// is ALL for the receiver type, which is a safe over-approximation.
func (d Domain) Union(other Domain) Domain {
	if d.IsNone() {
		if other.IsNone() {
			if d.typ != KindNull {
				return None(d.typ)
			}
			return None(other.typ)
		}
		return other
	}
	if other.IsNone() {
		return d
	}
	typ := d.typ
	if typ == KindNull {
		typ = other.typ
	}
	if d.typ != KindNull && other.typ != KindNull && d.typ != other.typ {
		return All(typ)
	}
	if d.IsAll() || other.IsAll() {
		return All(typ)
	}
	nullAllowed := d.nullAllowed || other.nullAllowed
	if d.kind == DomainDiscrete && other.kind == DomainDiscrete {
		values := make([]Value, 0, len(d.values)+len(other.values))
		values = append(values, d.values...)
		values = append(values, other.values...)
		out, err := NewDiscreteSet(typ, values...)
		if err != nil {
			return All(typ)
		}
		return out.WithNull(nullAllowed)
	}
	left, okLeft := d.toRanges()
	right, okRight := other.toRanges()
	if !okLeft || !okRight {
		return All(typ)
	}
	ranges, ok := normalizeRanges(append(left, right...))
	if !ok {
		if nullAllowed {
			return NullOnly(typ)
		}
		return None(typ)
	}
	out := Domain{kind: DomainRanges, typ: typ, ranges: ranges, nullAllowed: nullAllowed}
	if out.IsAll() {
		return All(typ)
	}
	return out
}

// Intersect returns the set intersection of d and other.
func (d Domain) Intersect(other Domain) Domain {
	if d.IsNone() || other.IsNone() {
		typ := d.typ
		if typ == KindNull {
			typ = other.typ
		}
		return None(typ)
	}
	typ := d.typ
	if typ == KindNull {
		typ = other.typ
	}
	if d.typ != KindNull && other.typ != KindNull && d.typ != other.typ {
		return None(typ)
	}
	nullAllowed := d.nullAllowed && other.nullAllowed
	if d.kind == DomainAll {
		return other.WithNull(nullAllowed)
	}
	if other.kind == DomainAll {
		return d.WithNull(nullAllowed)
	}
	if d.kind == DomainDiscrete && other.kind == DomainDiscrete {
		values := make([]Value, 0, min(len(d.values), len(other.values)))
		i, j := 0, 0
		for i < len(d.values) && j < len(other.values) {
			cmp := compareNonNull(d.values[i], other.values[j])
			switch {
			case cmp < 0:
				i++
			case cmp > 0:
				j++
			default:
				values = append(values, d.values[i])
				i++
				j++
			}
		}
		out, err := NewDiscreteSet(typ, values...)
		if err != nil {
			return None(typ)
		}
		return out.WithNull(nullAllowed)
	}
	if d.kind == DomainDiscrete {
		values := make([]Value, 0, len(d.values))
		for _, v := range d.values {
			if other.Contains(v) {
				values = append(values, v)
			}
		}
		out, err := NewDiscreteSet(typ, values...)
		if err != nil {
			return None(typ)
		}
		return out.WithNull(nullAllowed)
	}
	if other.kind == DomainDiscrete {
		return other.Intersect(d)
	}
	left, okLeft := d.toRanges()
	right, okRight := other.toRanges()
	if !okLeft || !okRight {
		return None(typ)
	}
	ranges := intersectRangeLists(left, right)
	out := Domain{kind: DomainRanges, typ: typ, ranges: ranges, nullAllowed: nullAllowed}
	if out.IsNone() {
		return None(typ)
	}
	if out.IsAll() {
		return All(typ)
	}
	return out
}

// Intersection is an alias for Intersect.
func (d Domain) Intersection(other Domain) Domain { return d.Intersect(other) }

func (d Domain) toRanges() ([]Range, bool) {
	switch d.kind {
	case DomainRanges:
		out := make([]Range, len(d.ranges))
		copy(out, d.ranges)
		return out, true
	case DomainDiscrete:
		out := make([]Range, 0, len(d.values))
		for _, v := range d.values {
			if v.Kind == KindFloat64 && math.IsNaN(v.Float64) {
				return nil, false
			}
			out = append(out, PointRange(v))
		}
		return out, true
	default:
		return nil, true
	}
}

func normalizeRanges(input []Range) ([]Range, bool) {
	if len(input) == 0 {
		return nil, false
	}
	out := make([]Range, 0, len(input))
	for _, r := range input {
		if validateRange(r) != nil {
			continue
		}
		if !r.Low.Unbounded {
			r.Low.Value = r.Low.Value.normalized()
		}
		if !r.High.Unbounded {
			r.High.Value = r.High.Value.normalized()
		}
		out = append(out, r)
	}
	if len(out) == 0 {
		return nil, false
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Low.Unbounded {
			return !out[j].Low.Unbounded
		}
		if out[j].Low.Unbounded {
			return false
		}
		cmp := compareNonNull(out[i].Low.Value, out[j].Low.Value)
		if cmp != 0 {
			return cmp < 0
		}
		if out[i].Low.Inclusive != out[j].Low.Inclusive {
			return out[i].Low.Inclusive
		}
		if out[i].High.Unbounded {
			return true
		}
		if out[j].High.Unbounded {
			return false
		}
		cmp = compareNonNull(out[i].High.Value, out[j].High.Value)
		if cmp != 0 {
			return cmp < 0
		}
		return out[i].High.Inclusive && !out[j].High.Inclusive
	})
	merged := make([]Range, 0, len(out))
	for _, r := range out {
		if len(merged) == 0 {
			merged = append(merged, r)
			continue
		}
		last := &merged[len(merged)-1]
		if rangesOverlapOrTouch(*last, r) {
			*last = mergeRanges(*last, r)
		} else {
			merged = append(merged, r)
		}
	}
	return merged, true
}

func rangesOverlapOrTouch(a, b Range) bool {
	if a.High.Unbounded || b.Low.Unbounded {
		return true
	}
	cmp := compareNonNull(a.High.Value, b.Low.Value)
	if cmp > 0 {
		return true
	}
	return cmp == 0 && (a.High.Inclusive || b.Low.Inclusive)
}

func mergeRanges(a, b Range) Range {
	out := a
	if b.Low.Unbounded || (!out.Low.Unbounded && compareNonNull(b.Low.Value, out.Low.Value) < 0) {
		out.Low = b.Low
	}
	if b.High.Unbounded {
		out.High = b.High
	} else if !out.High.Unbounded {
		cmp := compareNonNull(b.High.Value, out.High.Value)
		if cmp > 0 || (cmp == 0 && b.High.Inclusive) {
			out.High = b.High
		}
	}
	return out
}

func intersectRangeLists(left, right []Range) []Range {
	out := make([]Range, 0, len(left)+len(right))
	for _, a := range left {
		for _, b := range right {
			if r, ok := intersectRanges(a, b); ok {
				out = append(out, r)
			}
		}
	}
	ranges, ok := normalizeRanges(out)
	if !ok {
		return nil
	}
	return ranges
}

func intersectRanges(a, b Range) (Range, bool) {
	out := Range{Low: a.Low, High: a.High}
	if a.Low.Unbounded {
		out.Low = b.Low
	} else if !b.Low.Unbounded {
		cmp := compareNonNull(a.Low.Value, b.Low.Value)
		switch {
		case cmp < 0:
			out.Low = b.Low
		case cmp == 0:
			out.Low.Inclusive = a.Low.Inclusive && b.Low.Inclusive
		}
	}
	if a.High.Unbounded {
		out.High = b.High
	} else if !b.High.Unbounded {
		cmp := compareNonNull(a.High.Value, b.High.Value)
		switch {
		case cmp > 0:
			out.High = b.High
		case cmp == 0:
			out.High.Inclusive = a.High.Inclusive && b.High.Inclusive
		}
	}
	if validateRange(out) != nil {
		return Range{}, false
	}
	return out, true
}

// Compact widens excessive discrete sets to a single bounding range and then
// enforces the serialized byte budget. A zero or negative limit disables that
// particular check. Falling back to ALL is always a safe over-approximation.
func (d Domain) Compact(maxDistinctValues, maxSizeBytes int) Domain {
	if d.IsNone() {
		return d
	}
	out := d
	if maxDistinctValues > 0 {
		switch {
		case out.kind == DomainDiscrete && len(out.values) > maxDistinctValues:
			out = out.widenDiscrete()
		case out.kind == DomainRanges && len(out.ranges) > maxDistinctValues:
			out = out.widenRanges()
		}
	}
	if maxSizeBytes > 0 && out.SizeBytes() > maxSizeBytes {
		return All(d.typ)
	}
	return out
}

// Widen performs only the distinct-value widening step of Compact.
func (d Domain) Widen(maxDistinctValues int) Domain {
	return d.Compact(maxDistinctValues, 0)
}

func (d Domain) widenDiscrete() Domain {
	if len(d.values) == 0 {
		return d
	}
	for _, v := range d.values {
		if v.Kind == KindFloat64 && math.IsNaN(v.Float64) {
			return All(d.typ)
		}
	}
	low, high := d.values[0], d.values[len(d.values)-1]
	return Domain{
		kind:        DomainRanges,
		typ:         d.typ,
		nullAllowed: d.nullAllowed,
		ranges:      []Range{RangeBetween(low, high, true, true)},
	}
}

func (d Domain) widenRanges() Domain {
	if len(d.ranges) == 0 {
		return d
	}
	low := d.ranges[0].Low
	high := d.ranges[len(d.ranges)-1].High
	return Domain{
		kind:        DomainRanges,
		typ:         d.typ,
		nullAllowed: d.nullAllowed,
		ranges:      []Range{{Low: low, High: high}},
	}
}

// SizeBytes estimates the serialized size of the domain. It is deliberately
// deterministic and conservative enough to drive a byte-budget fallback.
func (d Domain) SizeBytes() int {
	size := 3
	if d.nullAllowed {
		size++
	}
	for _, v := range d.values {
		size += 1 + valueSize(v)
	}
	for _, r := range d.ranges {
		size++
		size += boundSize(r.Low) + boundSize(r.High)
	}
	return size
}

// SerializedSize is an alias for SizeBytes.
func (d Domain) SerializedSize() int { return d.SizeBytes() }

func boundSize(b Bound) int {
	if b.Unbounded {
		return 1
	}
	return 1 + valueSize(b.Value)
}

func valueSize(v Value) int {
	switch v.Kind {
	case KindInt64, KindFloat64:
		return 9
	case KindString:
		return 5 + len(v.String)
	default:
		return 1
	}
}

// Equal reports whether two domains describe exactly the same set.
func (d Domain) Equal(other Domain) bool {
	if d.IsNone() && other.IsNone() {
		return true
	}
	if d.IsNone() != other.IsNone() || d.nullAllowed != other.nullAllowed {
		return false
	}
	if d.typ != other.typ && d.typ != KindNull && other.typ != KindNull {
		return false
	}
	if d.HasNonNull() != other.HasNonNull() {
		return false
	}
	if !d.HasNonNull() {
		return true
	}
	if d.kind == DomainDiscrete && other.kind == DomainDiscrete {
		if len(d.values) != len(other.values) {
			return false
		}
		for i := range d.values {
			if compareNonNull(d.values[i], other.values[i]) != 0 {
				return false
			}
		}
		return true
	}
	a, okA := d.toRanges()
	b, okB := other.toRanges()
	if !okA || !okB {
		return false
	}
	na, okA := normalizeRanges(a)
	nb, okB := normalizeRanges(b)
	if !okA || !okB || len(na) != len(nb) {
		return false
	}
	for i := range na {
		if !equalRange(na[i], nb[i]) {
			return false
		}
	}
	return true
}

func equalRange(a, b Range) bool {
	if a.Low.Unbounded != b.Low.Unbounded || a.High.Unbounded != b.High.Unbounded {
		return false
	}
	if !a.Low.Unbounded {
		if a.Low.Inclusive != b.Low.Inclusive || compareNonNull(a.Low.Value, b.Low.Value) != 0 {
			return false
		}
	}
	if !a.High.Unbounded {
		if a.High.Inclusive != b.High.Inclusive || compareNonNull(a.High.Value, b.High.Value) != 0 {
			return false
		}
	}
	return true
}

// String implements fmt.Stringer.
func (d Domain) String() string {
	switch {
	case d.IsNone():
		return "NONE"
	case d.IsAll():
		return "ALL"
	}
	var parts []string
	if d.kind == DomainDiscrete {
		for _, v := range d.values {
			parts = append(parts, formatValue(v))
		}
	} else if d.kind == DomainRanges {
		for _, r := range d.ranges {
			parts = append(parts, rangeString(r))
		}
	}
	if d.nullAllowed {
		parts = append(parts, "NULL")
	}
	return "{" + strings.Join(parts, ", ") + "}"
}

func rangeString(r Range) string {
	left, right := "(", ")"
	if r.Low.Inclusive {
		left = "["
	}
	if r.High.Inclusive {
		right = "]"
	}
	low, high := "-inf", "+inf"
	if !r.Low.Unbounded {
		low = formatValue(r.Low.Value)
	}
	if !r.High.Unbounded {
		high = formatValue(r.High.Value)
	}
	return left + low + ", " + high + right
}

type valueKey struct {
	kind ValueKind
	i    int64
	f    uint64
	s    string
}

func makeValueKey(v Value) valueKey {
	key := valueKey{kind: v.Kind}
	switch v.Kind {
	case KindInt64:
		key.i = v.Int64
	case KindFloat64:
		key.f = math.Float64bits(v.Float64)
	case KindString:
		key.s = v.String
	}
	return key
}
