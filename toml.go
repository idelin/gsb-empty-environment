// Package toml provides an incremental, allocation-conscious TOML 1.0.0
// parser for arbitrarily segmented byte streams.
//
// A Parser consumes input only through Feed and never retains the complete
// source document. Completed values are exposed as path-bound Events. Input
// may be split at any byte boundary: the event sequence, decoded values, and
// source positions are independent of the chosen chunking.
package toml

import (
	"fmt"
	"math"
	"strconv"
	"strings"
)

// EventKind identifies the kind of a parser event.
type EventKind uint8

const (
	// EventKeyValue reports a key/value pair. Path includes every key segment,
	// from the root to the key that owns Value.
	EventKeyValue EventKind = iota + 1
	// EventTable reports an explicitly defined [table] header.
	EventTable
	// EventArrayTable reports a [[table]] header and its new element.
	EventArrayTable
)

func (k EventKind) String() string {
	switch k {
	case EventKeyValue:
		return "key-value"
	case EventTable:
		return "table"
	case EventArrayTable:
		return "array-table"
	default:
		return "unknown"
	}
}

// ValueKind identifies the normalized TOML type of a Value.
type ValueKind uint8

const (
	ValueString ValueKind = iota + 1
	ValueInteger
	ValueFloat
	ValueBoolean
	ValueOffsetDateTime
	ValueLocalDateTime
	ValueLocalDate
	ValueLocalTime
	ValueArray
	ValueInlineTable
)

func (k ValueKind) String() string {
	switch k {
	case ValueString:
		return "string"
	case ValueInteger:
		return "integer"
	case ValueFloat:
		return "float"
	case ValueBoolean:
		return "boolean"
	case ValueOffsetDateTime:
		return "offset-date-time"
	case ValueLocalDateTime:
		return "local-date-time"
	case ValueLocalDate:
		return "local-date"
	case ValueLocalTime:
		return "local-time"
	case ValueArray:
		return "array"
	case ValueInlineTable:
		return "inline-table"
	default:
		return "unknown"
	}
}

// Position is a one-based line and byte-column, plus a zero-based byte offset.
// Columns count bytes so positions remain stable for all UTF-8 input.
type Position struct {
	Offset int64
	Line   int
	Column int
}

func (p Position) String() string {
	return fmt.Sprintf("line %d, column %d", p.Line, p.Column)
}

// ParseError reports the first byte sequence that is not valid TOML.
type ParseError struct {
	Position Position
	Message  string
}

func (e *ParseError) Error() string {
	if e == nil {
		return "<nil>"
	}
	return fmt.Sprintf("%s at %s", e.Message, e.Position)
}

// Event is a completed key/value or table observation.
//
// ArrayIndexes has the same length as Path. An entry is the zero-based
// selected element for an array-of-tables segment and is -1 for an ordinary
// key segment. For example, [[servers]] followed by a port key and a second
// header produces paths with ArrayIndexes [0, -1] and [1, -1].
//
// ValuePosition points at the first byte of the value for EventKeyValue and
// equals Position for table events.
type Event struct {
	Kind          EventKind
	Path          []string
	ArrayIndexes  []int
	Position      Position
	ValuePosition Position
	Value         Value
}

// PathString renders a path using TOML's dotted-key notation. Array elements
// are annotated as key[index].
func (e Event) PathString() string {
	var b strings.Builder
	for i, key := range e.Path {
		if i != 0 {
			b.WriteByte('.')
		}
		b.WriteString(key)
		if i < len(e.ArrayIndexes) && e.ArrayIndexes[i] >= 0 {
			b.WriteByte('[')
			b.WriteString(strconv.Itoa(e.ArrayIndexes[i]))
			b.WriteByte(']')
		}
	}
	return b.String()
}

// LocalDate is a TOML local date.
type LocalDate struct {
	Year  int
	Month int
	Day   int
}

func (d LocalDate) String() string {
	return fmt.Sprintf("%04d-%02d-%02d", d.Year, d.Month, d.Day)
}

// LocalTime is a TOML local time. Fraction preserves every fractional-second
// digit; Nanosecond is the value truncated to nanosecond precision.
type LocalTime struct {
	Hour       int
	Minute     int
	Second     int
	Nanosecond int
	Fraction   string
}

func (t LocalTime) String() string {
	s := fmt.Sprintf("%02d:%02d:%02d", t.Hour, t.Minute, t.Second)
	if t.Fraction != "" {
		s += "." + t.Fraction
	}
	return s
}

// LocalDateTime is a TOML local date-time.
type LocalDateTime struct {
	Date LocalDate
	Time LocalTime
}

func (d LocalDateTime) String() string {
	return d.Date.String() + "T" + d.Time.String()
}

// OffsetDateTime is a TOML offset date-time. OffsetSeconds is east of UTC.
// An offset of zero renders as Z; the source spelling (+00:00 or Z) is not
// semantically significant.
type OffsetDateTime struct {
	DateTime      LocalDateTime
	OffsetSeconds int
}

func (d OffsetDateTime) String() string {
	s := d.DateTime.String()
	if d.OffsetSeconds == 0 {
		return s + "Z"
	}
	off := d.OffsetSeconds
	sign := byte('+')
	if off < 0 {
		sign = '-'
		off = -off
	}
	return fmt.Sprintf("%s%c%02d:%02d", s, sign, off/3600, (off%3600)/60)
}

// TableEntry preserves the source order of an inline table.
type TableEntry struct {
	Key   string
	Value Value
}

// Table is the normalized value of an inline table.
type Table struct {
	Entries []TableEntry
}

// Get returns the first entry with key.
func (t Table) Get(key string) (Value, bool) {
	for i := range t.Entries {
		if t.Entries[i].Key == key {
			return t.Entries[i].Value, true
		}
	}
	return Value{}, false
}

// Value is one normalized TOML value. Only fields selected by Kind are
// meaningful. Text is used for String; Integer for Integer; Float for Float;
// Boolean for Boolean; Date, Time, DateTime, or DatedTime for the four
// temporal kinds; Array for arrays; and Table for inline tables.
type Value struct {
	Kind ValueKind

	Boolean bool

	Integer int64
	Float   float64
	Text    string
	Array   []Value
	Table   Table

	Date          LocalDate
	Time          LocalTime
	OffsetSeconds int
}

// LocalDateTime returns the temporal fields for a local-date-time value.
func (v Value) LocalDateTime() LocalDateTime {
	return LocalDateTime{Date: v.Date, Time: v.Time}
}

// OffsetDateTime returns the temporal fields for an offset-date-time value.
func (v Value) OffsetDateTime() OffsetDateTime {
	return OffsetDateTime{DateTime: LocalDateTime{Date: v.Date, Time: v.Time}, OffsetSeconds: v.OffsetSeconds}
}

// Interface returns the normalized value using standard Go scalar types and
// the date/time types above. Inline tables become map[string]any while their
// source order remains available through Value.Table.
func (v Value) Interface() any {
	switch v.Kind {
	case ValueString:
		return v.Text
	case ValueInteger:
		return v.Integer
	case ValueFloat:
		return v.Float
	case ValueBoolean:
		return v.Boolean
	case ValueOffsetDateTime:
		return v.OffsetDateTime()
	case ValueLocalDateTime:
		return v.LocalDateTime()
	case ValueLocalDate:
		return v.Date
	case ValueLocalTime:
		return v.Time
	case ValueArray:
		out := make([]any, len(v.Array))
		for i := range v.Array {
			out[i] = v.Array[i].Interface()
		}
		return out
	case ValueInlineTable:
		out := make(map[string]any, len(v.Table.Entries))
		for i := range v.Table.Entries {
			entry := &v.Table.Entries[i]
			out[entry.Key] = entry.Value.Interface()
		}
		return out
	default:
		return nil
	}
}

// String renders a value in normalized TOML notation. Strings are quoted and
// escaped so distinct string values remain distinguishable.
func (v Value) String() string {
	switch v.Kind {
	case ValueString:
		return strconv.Quote(v.Text)
	case ValueInteger:
		return strconv.FormatInt(v.Integer, 10)
	case ValueFloat:
		switch {
		case math.IsNaN(v.Float):
			return "nan"
		case math.IsInf(v.Float, 1):
			return "inf"
		case math.IsInf(v.Float, -1):
			return "-inf"
		default:
			return strconv.FormatFloat(v.Float, 'g', -1, 64)
		}
	case ValueBoolean:
		if v.Boolean {
			return "true"
		}
		return "false"
	case ValueOffsetDateTime:
		return v.OffsetDateTime().String()
	case ValueLocalDateTime:
		return v.LocalDateTime().String()
	case ValueLocalDate:
		return v.Date.String()
	case ValueLocalTime:
		return v.Time.String()
	case ValueArray:
		var b strings.Builder
		b.WriteByte('[')
		for i := range v.Array {
			if i != 0 {
				b.WriteString(", ")
			}
			b.WriteString(v.Array[i].String())
		}
		b.WriteByte(']')
		return b.String()
	case ValueInlineTable:
		var b strings.Builder
		b.WriteByte('{')
		for i := range v.Table.Entries {
			if i != 0 {
				b.WriteString(", ")
			}
			b.WriteString(strconv.Quote(v.Table.Entries[i].Key))
			b.WriteString(" = ")
			b.WriteString(v.Table.Entries[i].Value.String())
		}
		b.WriteByte('}')
		return b.String()
	default:
		return "<invalid>"
	}
}
