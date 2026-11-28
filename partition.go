package iceberg

import (
	"encoding/binary"
	"fmt"
	"math"
	"strings"
	"time"
)

// TransformKind is the kind of an Iceberg partition transform.
type TransformKind string

const (
	TransformIdentity TransformKind = "identity"
	TransformDay      TransformKind = "day"
	TransformHour     TransformKind = "hour"
	TransformMonth    TransformKind = "month"
	TransformYear     TransformKind = "year"
	TransformBucket   TransformKind = "bucket"
	TransformTruncate TransformKind = "truncate"
	TransformVoid     TransformKind = "void"
)

// Transform is a parameterized, JSON-friendly partition transform.
type Transform struct {
	Kind  TransformKind `json:"kind"`
	Param int           `json:"param,omitempty"`
}

func Identity() Transform      { return Transform{Kind: TransformIdentity} }
func Day() Transform           { return Transform{Kind: TransformDay} }
func Hour() Transform          { return Transform{Kind: TransformHour} }
func Month() Transform         { return Transform{Kind: TransformMonth} }
func Year() Transform          { return Transform{Kind: TransformYear} }
func Void() Transform          { return Transform{Kind: TransformVoid} }
func Bucket(n int) Transform   { return Transform{Kind: TransformBucket, Param: n} }
func Truncate(n int) Transform { return Transform{Kind: TransformTruncate, Param: n} }

func (t Transform) String() string {
	switch t.Kind {
	case TransformBucket, TransformTruncate:
		return fmt.Sprintf("%s[%d]", t.Kind, t.Param)
	default:
		return string(t.Kind)
	}
}

// Validate checks transform parameters.
func (t Transform) Validate() error {
	switch t.Kind {
	case TransformIdentity, TransformDay, TransformHour, TransformMonth,
		TransformYear, TransformVoid:
		return nil
	case TransformBucket, TransformTruncate:
		if t.Param <= 0 {
			return fmt.Errorf("iceberg: transform %s requires a positive parameter", t.Kind)
		}
		return nil
	default:
		return fmt.Errorf("iceberg: unknown transform %q", t.Kind)
	}
}

// ResultType returns the type of the partition value produced by t for a
// source column of type src.
func (t Transform) ResultType(src Type) Type {
	switch t.Kind {
	case TransformDay, TransformHour, TransformMonth, TransformYear, TransformBucket:
		return IntType()
	case TransformTruncate:
		return src
	default:
		return src
	}
}

// Apply transforms v. When the source type is not known, int64 values are
// interpreted as timestamp microseconds. Prefer ApplyTyped in writers.
func (t Transform) Apply(v any) (any, error) {
	if v == nil || t.Kind == TransformVoid {
		return nil, nil
	}
	switch t.Kind {
	case TransformIdentity:
		return v, nil
	case TransformDay, TransformHour, TransformMonth, TransformYear:
		micros, err := valueMicros(TimestampType(), v)
		if err != nil {
			return nil, err
		}
		return transformTimePart(t.Kind, micros), nil
	case TransformBucket:
		n, err := toInt64(v)
		if err != nil {
			return nil, err
		}
		var buf [8]byte
		binary.LittleEndian.PutUint64(buf[:], uint64(n))
		return int32(int64(murmur3_32(buf[:], 0)) % int64(t.Param)), nil
	case TransformTruncate:
		return truncateValue(nil, t.Param, v)
	default:
		return nil, fmt.Errorf("iceberg: unknown transform %q", t.Kind)
	}
}

// ApplyTyped transforms v using the source column type. This is the correct
// entry point for date and timestamp columns.
func (t Transform) ApplyTyped(src Type, v any) (any, error) {
	if v == nil || t.Kind == TransformVoid {
		return nil, nil
	}
	if err := src.Validate(); err != nil {
		return nil, err
	}
	switch t.Kind {
	case TransformIdentity:
		return NormalizeValue(src, v)
	case TransformDay, TransformHour, TransformMonth, TransformYear:
		micros, err := valueMicros(src, v)
		if err != nil {
			return nil, err
		}
		if t.Kind == TransformHour && src.Kind == KindDate {
			return nil, fmt.Errorf("iceberg: hour transform is not valid for date")
		}
		return transformTimePart(t.Kind, micros), nil
	case TransformBucket:
		nv, err := NormalizeValue(src, v)
		if err != nil {
			return nil, err
		}
		b, err := bucketBytes(src, nv)
		if err != nil {
			return nil, err
		}
		h := murmur3_32(b, 0)
		return int32(int64(h) % int64(t.Param)), nil
	case TransformTruncate:
		nv, err := NormalizeValue(src, v)
		if err != nil {
			return nil, err
		}
		return truncateValue(&src, t.Param, nv)
	default:
		return nil, fmt.Errorf("iceberg: unknown transform %q", t.Kind)
	}
}

func valueMicros(src Type, v any) (int64, error) {
	if src.Kind == KindDate {
		n, err := NormalizeValue(src, v)
		if err != nil {
			return 0, err
		}
		return int64(n.(int32)) * 86400 * 1e6, nil
	}
	if src.timestampLike() {
		n, err := NormalizeValue(src, v)
		if err != nil {
			return 0, err
		}
		return n.(int64), nil
	}
	if tm, ok := v.(time.Time); ok {
		return tm.UTC().UnixMicro(), nil
	}
	return toInt64(v)
}

func transformTimePart(kind TransformKind, micros int64) int32 {
	seconds := floorDiv(micros, 1e6)
	days := floorDiv(seconds, 86400)
	switch kind {
	case TransformDay:
		return int32(days)
	case TransformHour:
		return int32(floorDiv(seconds, 3600))
	case TransformMonth:
		tm := time.Unix(days*86400, 0).UTC()
		return int32((tm.Year()-1970)*12 + int(tm.Month()) - 1)
	case TransformYear:
		tm := time.Unix(days*86400, 0).UTC()
		return int32(tm.Year() - 1970)
	default:
		return 0
	}
}

func truncateValue(src *Type, width int, v any) (any, error) {
	if width <= 0 {
		return nil, fmt.Errorf("iceberg: truncate width must be positive")
	}
	switch x := v.(type) {
	case string:
		runes := []rune(x)
		if len(runes) > width {
			return string(runes[:width]), nil
		}
		return x, nil
	case []byte:
		if len(x) > width {
			return append([]byte(nil), x[:width]...), nil
		}
		return append([]byte(nil), x...), nil
	default:
		n, err := toInt64(v)
		if err != nil {
			return nil, fmt.Errorf("iceberg: cannot truncate %v", v)
		}
		r := n % int64(width)
		if r < 0 {
			r += int64(width)
		}
		n -= r
		if src != nil && src.Kind == KindInt {
			return int32(n), nil
		}
		return n, nil
	}
}

func bucketBytes(t Type, v any) ([]byte, error) {
	switch t.Kind {
	case KindInt, KindDate:
		var b [4]byte
		binary.LittleEndian.PutUint32(b[:], uint32(v.(int32)))
		return b[:], nil
	case KindLong, KindTime, KindTimestamp, KindTimestamptz:
		var b [8]byte
		binary.LittleEndian.PutUint64(b[:], uint64(v.(int64)))
		return b[:], nil
	case KindString, KindUUID:
		return []byte(v.(string)), nil
	case KindBinary, KindFixed:
		return v.([]byte), nil
	case KindFloat:
		var b [4]byte
		binary.LittleEndian.PutUint32(b[:], math.Float32bits(v.(float32)))
		return b[:], nil
	case KindDouble:
		var b [8]byte
		binary.LittleEndian.PutUint64(b[:], math.Float64bits(v.(float64)))
		return b[:], nil
	case KindBoolean:
		if v.(bool) {
			return []byte{1}, nil
		}
		return []byte{0}, nil
	default:
		return nil, fmt.Errorf("iceberg: bucket transform does not support %s", t)
	}
}

func floorDiv(a, b int64) int64 {
	q := a / b
	if (a%b != 0) && ((a < 0) != (b < 0)) {
		q--
	}
	return q
}

// PartitionField maps one source column through a transform into a
// partition value with its own stable field ID.
type PartitionField struct {
	SourceID  FieldID   `json:"source_id"`
	FieldID   FieldID   `json:"field_id"`
	Name      string    `json:"name"`
	Transform Transform `json:"transform"`
}

// PartitionSpec is one version of a table's partitioning. All versions are
// registered in Metadata.PartitionSpecs and never replaced.
type PartitionSpec struct {
	SpecID int              `json:"spec_id"`
	Fields []PartitionField `json:"fields,omitempty"`
}

// NewPartitionSpec builds a spec from fields.
func NewPartitionSpec(specID int, fields ...PartitionField) PartitionSpec {
	return PartitionSpec{SpecID: specID, Fields: append([]PartitionField(nil), fields...)}
}

// UnpartitionedSpec returns spec 0 with no fields.
func UnpartitionedSpec() PartitionSpec { return PartitionSpec{SpecID: 0} }

func (s PartitionSpec) Clone() PartitionSpec {
	out := s
	out.Fields = append([]PartitionField(nil), s.Fields...)
	return out
}

func (s PartitionSpec) IsUnpartitioned() bool { return len(s.Fields) == 0 }

// FieldForSource returns the first partition field sourced from sourceID.
func (s PartitionSpec) FieldForSource(sourceID FieldID) (PartitionField, bool) {
	for _, f := range s.Fields {
		if f.SourceID == sourceID {
			return f, true
		}
	}
	return PartitionField{}, false
}

// Validate checks a spec against a schema.
func (s PartitionSpec) Validate(schema Schema) error {
	if s.SpecID < 0 {
		return fmt.Errorf("%w: negative partition spec id %d", ErrInvalidMetadata, s.SpecID)
	}
	fieldIDs := make(map[FieldID]struct{}, len(s.Fields))
	for _, pf := range s.Fields {
		if pf.FieldID <= 0 {
			return fmt.Errorf("%w: partition field %q has invalid id", ErrInvalidMetadata, pf.Name)
		}
		if _, ok := fieldIDs[pf.FieldID]; ok {
			return fmt.Errorf("%w: duplicate partition field id %d", ErrInvalidMetadata, pf.FieldID)
		}
		fieldIDs[pf.FieldID] = struct{}{}
		src, ok := schema.Field(pf.SourceID)
		if !ok {
			return fmt.Errorf("%w: partition source field id %d is absent from schema %d",
				ErrInvalidMetadata, pf.SourceID, schema.SchemaID)
		}
		if err := pf.Transform.Validate(); err != nil {
			return err
		}
		switch pf.Transform.Kind {
		case TransformDay, TransformHour, TransformMonth, TransformYear:
			if src.Type.Kind != KindDate && !src.Type.timestampLike() {
				return fmt.Errorf("%w: %s transform requires date or timestamp source %q",
					ErrInvalidMetadata, pf.Transform.Kind, src.Name)
			}
		case TransformBucket:
			switch src.Type.Kind {
			case KindInt, KindLong, KindDate, KindTime, KindTimestamp,
				KindTimestamptz, KindString, KindUUID, KindBinary, KindFixed:
			default:
				return fmt.Errorf("%w: bucket transform does not support source %q",
					ErrInvalidMetadata, src.Name)
			}
		case TransformTruncate:
			switch src.Type.Kind {
			case KindInt, KindLong, KindString, KindBinary:
			default:
				return fmt.Errorf("%w: truncate transform does not support source %q",
					ErrInvalidMetadata, src.Name)
			}
		}
	}
	return nil
}

// Partition computes the partition tuple for row. The returned map is keyed
// by partition field ID, not by source column or field name.
func (s PartitionSpec) Partition(schema Schema, row Record) (map[FieldID]any, error) {
	if len(s.Fields) == 0 {
		return map[FieldID]any{}, nil
	}
	out := make(map[FieldID]any, len(s.Fields))
	for _, pf := range s.Fields {
		src, ok := schema.Field(pf.SourceID)
		if !ok {
			return nil, fmt.Errorf("%w: partition source field %d missing from schema %d",
				ErrSchema, pf.SourceID, schema.SchemaID)
		}
		v := row[pf.SourceID]
		if v == nil {
			out[pf.FieldID] = nil
			continue
		}
		tv, err := pf.Transform.ApplyTyped(src.Type, v)
		if err != nil {
			return nil, fmt.Errorf("iceberg: partition column %q: %w", src.Name, err)
		}
		out[pf.FieldID] = tv
	}
	return out, nil
}

// PartitionsEqual compares two partition tuples for the same spec.
func PartitionsEqual(spec PartitionSpec, a, b map[FieldID]any) (bool, error) {
	for _, pf := range spec.Fields {
		va, oka := a[pf.FieldID]
		vb, okb := b[pf.FieldID]
		if !oka || !okb {
			if oka != okb {
				return false, nil
			}
			continue
		}
		if va == nil || vb == nil {
			if va != nil || vb != nil {
				return false, nil
			}
			continue
		}
		// Partition values are compared using the transform result type.
		// The source type is not needed for ordering of equal-typed values.
		c, err := compareRaw(va, vb)
		if err != nil {
			return false, err
		}
		if c != 0 {
			return false, nil
		}
	}
	return true, nil
}

func compareRaw(a, b any) (int, error) {
	if a == nil || b == nil {
		if a == nil && b == nil {
			return 0, nil
		}
		return 0, fmt.Errorf("iceberg: cannot order null and non-null")
	}
	if na, ok := numericAsFloat(a); ok {
		if nb, ok := numericAsFloat(b); ok {
			return cmpFloat(na, nb), nil
		}
	}
	switch x := a.(type) {
	case string:
		y, ok := b.(string)
		if !ok {
			return 0, fmt.Errorf("iceberg: incompatible partition values %T and %T", a, b)
		}
		return strings.Compare(x, y), nil
	case []byte:
		y, ok := b.([]byte)
		if !ok {
			return 0, fmt.Errorf("iceberg: incompatible partition values %T and %T", a, b)
		}
		return strings.Compare(string(x), string(y)), nil
	case bool:
		y, ok := b.(bool)
		if !ok {
			return 0, fmt.Errorf("iceberg: incompatible partition values %T and %T", a, b)
		}
		if x == y {
			return 0, nil
		}
		if !x {
			return -1, nil
		}
		return 1, nil
	default:
		return 0, fmt.Errorf("iceberg: incompatible partition values %T and %T", a, b)
	}
}

func numericAsFloat(v any) (float64, bool) {
	switch x := v.(type) {
	case int:
		return float64(x), true
	case int32:
		return float64(x), true
	case int64:
		return float64(x), true
	case float32:
		return float64(x), true
	case float64:
		return x, true
	default:
		return 0, false
	}
}

// SourceRange maps a partition value back to the range of source column
// values that can land in that partition. ok is false for transforms such as
// bucket where a single partition value has no contiguous source range.
func (t Transform) SourceRange(src Type, part any) (lo, hi any, ok bool) {
	if part == nil || t.Kind == TransformVoid || t.Kind == TransformBucket {
		return nil, nil, false
	}
	switch t.Kind {
	case TransformIdentity:
		nv, err := NormalizeValue(src, part)
		if err != nil {
			return nil, nil, false
		}
		return nv, nv, true
	case TransformDay:
		day, err := toInt64(part)
		if err != nil {
			return nil, nil, false
		}
		if src.Kind == KindDate {
			return int32(day), int32(day), true
		}
		return day * 86400 * 1e6, (day+1)*86400*1e6 - 1, true
	case TransformHour:
		hour, err := toInt64(part)
		if err != nil {
			return nil, nil, false
		}
		return hour * 3600 * 1e6, (hour+1)*3600*1e6 - 1, true
	case TransformMonth:
		month, err := toInt64(part)
		if err != nil {
			return nil, nil, false
		}
		start := time.Date(1970+int(month)/12, time.Month(int(month)%12+1), 1, 0, 0, 0, 0, time.UTC)
		end := start.AddDate(0, 1, 0).Add(-time.Microsecond)
		if src.Kind == KindDate {
			return int32(start.Unix() / 86400), int32(end.Unix() / 86400), true
		}
		return start.UnixMicro(), end.UnixMicro(), true
	case TransformYear:
		year, err := toInt64(part)
		if err != nil {
			return nil, nil, false
		}
		start := time.Date(1970+int(year), 1, 1, 0, 0, 0, 0, time.UTC)
		end := start.AddDate(1, 0, 0).Add(-time.Microsecond)
		if src.Kind == KindDate {
			return int32(start.Unix() / 86400), int32(end.Unix() / 86400), true
		}
		return start.UnixMicro(), end.UnixMicro(), true
	case TransformTruncate:
		switch src.Kind {
		case KindInt, KindLong:
			n, err := toInt64(part)
			if err != nil {
				return nil, nil, false
			}
			if src.Kind == KindInt {
				return int32(n), int32(n + int64(t.Param) - 1), true
			}
			return n, n + int64(t.Param) - 1, true
		case KindString:
			prefix, ok := part.(string)
			if !ok {
				return nil, nil, false
			}
			// A conservative upper bound: all strings with this prefix sort
			// below prefix with a maximal rune appended.
			return prefix, prefix + "\U0010FFFF", true
		}
	}
	return nil, nil, false
}

// PartitionSummary holds per-partition-field bounds for a manifest or group
// of files.
type PartitionSummary struct {
	ContainsNull bool            `json:"contains_null,omitempty"`
	LowerBounds  map[FieldID]any `json:"lower_bounds,omitempty"`
	UpperBounds  map[FieldID]any `json:"upper_bounds,omitempty"`
}

func summarizePartitions(spec PartitionSpec, files []DataFile) PartitionSummary {
	out := PartitionSummary{
		LowerBounds: map[FieldID]any{},
		UpperBounds: map[FieldID]any{},
	}
	for _, f := range files {
		for _, pf := range spec.Fields {
			v, ok := f.Partition[pf.FieldID]
			if !ok || v == nil {
				out.ContainsNull = true
				continue
			}
			if old, ok := out.LowerBounds[pf.FieldID]; !ok {
				out.LowerBounds[pf.FieldID] = v
			} else if c, err := compareRaw(v, old); err == nil && c < 0 {
				out.LowerBounds[pf.FieldID] = v
			}
			if old, ok := out.UpperBounds[pf.FieldID]; !ok {
				out.UpperBounds[pf.FieldID] = v
			} else if c, err := compareRaw(v, old); err == nil && c > 0 {
				out.UpperBounds[pf.FieldID] = v
			}
		}
	}
	return out
}
