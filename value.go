package indexsplit

import (
	"encoding/binary"
	"fmt"
	"math"
)

// ValueKind identifies the scalar type stored in a Value.
type ValueKind uint8

const (
	NullKind ValueKind = iota
	IntKind
	FloatKind
	StringKind
	BoolKind
)

// Value is a comparable SQL scalar. The zero Value is SQL NULL.
type Value struct {
	Kind  ValueKind
	Int   int64
	Float float64
	Str   string
	Bool  bool
}

func NullValue() Value { return Value{Kind: NullKind} }

func IntValue(v int64) Value { return Value{Kind: IntKind, Int: v} }

func FloatValue(v float64) Value { return Value{Kind: FloatKind, Float: v} }

func StringValue(v string) Value { return Value{Kind: StringKind, Str: v} }

func BoolValue(v bool) Value { return Value{Kind: BoolKind, Bool: v} }

// FromAny converts ordinary Go scalars into Value.
func FromAny(v any) Value {
	switch x := v.(type) {
	case nil:
		return NullValue()
	case Value:
		return x
	case int:
		return IntValue(int64(x))
	case int8:
		return IntValue(int64(x))
	case int16:
		return IntValue(int64(x))
	case int32:
		return IntValue(int64(x))
	case int64:
		return IntValue(x)
	case uint:
		return IntValue(int64(x))
	case uint64:
		return IntValue(int64(x))
	case float32:
		return FloatValue(float64(x))
	case float64:
		return FloatValue(x)
	case string:
		return StringValue(x)
	case bool:
		return BoolValue(x)
	default:
		return StringValue(fmt.Sprint(x))
	}
}

func (v Value) IsNull() bool { return v.Kind == NullKind }

// EvalValue lets a scalar Value be used directly as a ValueExpression.
func (v Value) EvalValue(Row) Value { return v }

func (v Value) String() string {
	switch v.Kind {
	case NullKind:
		return "NULL"
	case IntKind:
		return fmt.Sprintf("%d", v.Int)
	case FloatKind:
		return fmt.Sprintf("%g", v.Float)
	case StringKind:
		return fmt.Sprintf("%q", v.Str)
	case BoolKind:
		if v.Bool {
			return "TRUE"
		}
		return "FALSE"
	default:
		return "?"
	}
}

func ValuesEqual(a, b Value) bool {
	if a.Kind != b.Kind {
		if a.Kind == IntKind && b.Kind == FloatKind {
			return float64(a.Int) == b.Float
		}
		if a.Kind == FloatKind && b.Kind == IntKind {
			return a.Float == float64(b.Int)
		}
		return false
	}
	switch a.Kind {
	case NullKind:
		return true
	case IntKind:
		return a.Int == b.Int
	case FloatKind:
		return a.Float == b.Float
	case StringKind:
		return a.Str == b.Str
	case BoolKind:
		return a.Bool == b.Bool
	default:
		return false
	}
}

// CompareValues returns -1, 0, or 1. The boolean result is false when either
// value is NULL or the two scalar types are not order-comparable.
func CompareValues(a, b Value) (int, bool) {
	if a.IsNull() || b.IsNull() {
		return 0, false
	}
	if a.Kind == IntKind && b.Kind == IntKind {
		switch {
		case a.Int < b.Int:
			return -1, true
		case a.Int > b.Int:
			return 1, true
		default:
			return 0, true
		}
	}
	if a.Kind == FloatKind && b.Kind == FloatKind {
		switch {
		case a.Float < b.Float:
			return -1, true
		case a.Float > b.Float:
			return 1, true
		default:
			return 0, true
		}
	}
	if (a.Kind == IntKind && b.Kind == FloatKind) || (a.Kind == FloatKind && b.Kind == IntKind) {
		af, bf := float64(a.Int), float64(b.Int)
		if a.Kind == FloatKind {
			af = a.Float
		}
		if b.Kind == FloatKind {
			bf = b.Float
		}
		switch {
		case af < bf:
			return -1, true
		case af > bf:
			return 1, true
		default:
			return 0, true
		}
	}
	if a.Kind == StringKind && b.Kind == StringKind {
		return compareStrings(a.Str, b.Str), true
	}
	if a.Kind == BoolKind && b.Kind == BoolKind {
		if a.Bool == b.Bool {
			return 0, true
		}
		if !a.Bool {
			return -1, true
		}
		return 1, true
	}
	return 0, false
}

func compareStrings(a, b string) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

func appendEncodedValue(dst []byte, v Value) []byte {
	dst = append(dst, byte(v.Kind))
	switch v.Kind {
	case NullKind:
		return dst
	case IntKind:
		var buf [8]byte
		binary.BigEndian.PutUint64(buf[:], uint64(v.Int))
		return append(dst, buf[:]...)
	case FloatKind:
		var buf [8]byte
		binary.BigEndian.PutUint64(buf[:], math.Float64bits(v.Float))
		return append(dst, buf[:]...)
	case StringKind:
		var lenBuf [4]byte
		binary.BigEndian.PutUint32(lenBuf[:], uint32(len(v.Str)))
		dst = append(dst, lenBuf[:]...)
		return append(dst, v.Str...)
	case BoolKind:
		if v.Bool {
			return append(dst, 1)
		}
		return append(dst, 0)
	default:
		return dst
	}
}

// EncodeKey produces a deterministic map key for an index key tuple.
func EncodeKey(key []Value) string {
	var buf []byte
	for _, v := range key {
		buf = appendEncodedValue(buf, v)
	}
	return string(buf)
}

func cloneValues(in []Value) []Value {
	if in == nil {
		return nil
	}
	out := make([]Value, len(in))
	copy(out, in)
	return out
}

// Tri is the SQL three-valued logic result.
type Tri int8

const (
	TriUnknown Tri = iota
	TriFalse
	TriTrue
)

func (t Tri) String() string {
	switch t {
	case TriTrue:
		return "TRUE"
	case TriFalse:
		return "FALSE"
	default:
		return "UNKNOWN"
	}
}

func boolTri(v bool) Tri {
	if v {
		return TriTrue
	}
	return TriFalse
}

func triNot(t Tri) Tri {
	switch t {
	case TriTrue:
		return TriFalse
	case TriFalse:
		return TriTrue
	default:
		return TriUnknown
	}
}

func triAnd(a, b Tri) Tri {
	if a == TriFalse || b == TriFalse {
		return TriFalse
	}
	if a == TriTrue && b == TriTrue {
		return TriTrue
	}
	return TriUnknown
}

func triOr(a, b Tri) Tri {
	if a == TriTrue || b == TriTrue {
		return TriTrue
	}
	if a == TriFalse && b == TriFalse {
		return TriFalse
	}
	return TriUnknown
}

// Row is one table row keyed by column name. A missing column is SQL NULL.
type Row map[string]Value

// ValueExpression evaluates a scalar expression against an old row.
type ValueExpression interface {
	EvalValue(Row) Value
}

// Predicate evaluates a SQL three-valued predicate.
type Predicate interface {
	EvalPredicate(Row) Tri
}

// LiteralExpr is a scalar literal.
type LiteralExpr struct{ Value Value }

func (e LiteralExpr) EvalValue(Row) Value { return e.Value }

// ColumnExpr references a row column.
type ColumnExpr struct{ Name string }

func (e ColumnExpr) EvalValue(row Row) Value {
	v, ok := row[e.Name]
	if !ok {
		return NullValue()
	}
	return v
}

// ConstPredicate is a constant predicate.
type ConstPredicate struct{ Value Value }

func (p ConstPredicate) EvalPredicate(Row) Tri {
	if p.Value.IsNull() {
		return TriUnknown
	}
	if p.Value.Kind == BoolKind {
		return boolTri(p.Value.Bool)
	}
	if p.Value.Kind == IntKind {
		return boolTri(p.Value.Int != 0)
	}
	if p.Value.Kind == FloatKind {
		return boolTri(p.Value.Float != 0)
	}
	return TriTrue
}

// CompareOp is a SQL comparison operator.
type CompareOp uint8

const (
	OpEQ CompareOp = iota
	OpNE
	OpLT
	OpLE
	OpGT
	OpGE
)

// CompareExpr compares two scalar expressions using SQL NULL semantics.
type CompareExpr struct {
	Op    CompareOp
	Left  ValueExpression
	Right ValueExpression
}

func (e *CompareExpr) EvalPredicate(row Row) Tri {
	left := e.Left.EvalValue(row)
	right := e.Right.EvalValue(row)
	if left.IsNull() || right.IsNull() {
		return TriUnknown
	}
	cmp, ok := CompareValues(left, right)
	if !ok {
		return TriUnknown
	}
	var result bool
	switch e.Op {
	case OpEQ:
		result = cmp == 0
	case OpNE:
		result = cmp != 0
	case OpLT:
		result = cmp < 0
	case OpLE:
		result = cmp <= 0
	case OpGT:
		result = cmp > 0
	case OpGE:
		result = cmp >= 0
	default:
		return TriUnknown
	}
	return boolTri(result)
}

// LogicOp is AND or OR.
type LogicOp uint8

const (
	LogicAnd LogicOp = iota
	LogicOr
)

// LogicExpr combines predicates with SQL three-valued logic.
type LogicExpr struct {
	Op    LogicOp
	Left  Predicate
	Right Predicate
}

func (e *LogicExpr) EvalPredicate(row Row) Tri {
	left := e.Left.EvalPredicate(row)
	right := e.Right.EvalPredicate(row)
	if e.Op == LogicAnd {
		return triAnd(left, right)
	}
	return triOr(left, right)
}

// NotExpr negates a predicate while preserving UNKNOWN.
type NotExpr struct{ Predicate Predicate }

func (e *NotExpr) EvalPredicate(row Row) Tri {
	return triNot(e.Predicate.EvalPredicate(row))
}

// IsNullExpr implements IS NULL and IS NOT NULL.
type IsNullExpr struct {
	Expr    ValueExpression
	Negated bool
}

func (e *IsNullExpr) EvalPredicate(row Row) Tri {
	isNull := e.Expr.EvalValue(row).IsNull()
	if e.Negated {
		isNull = !isNull
	}
	return boolTri(isNull)
}

// Eq is a convenience constructor for equality comparisons.
func Eq(left, right ValueExpression) *CompareExpr {
	return &CompareExpr{Op: OpEQ, Left: left, Right: right}
}

// Col is a convenience constructor for a column reference.
func Col(name string) ColumnExpr { return ColumnExpr{Name: name} }
