package iceberg

import (
	"fmt"
)

// Expr is a boolean row predicate. Predicates are bound to stable field IDs.
type Expr interface {
	exprNode()
}

// Op is a predicate comparison operator.
type Op uint8

const (
	OpEqual Op = iota
	OpNotEqual
	OpLessThan
	OpLessThanOrEqual
	OpGreaterThan
	OpGreaterThanOrEqual
	OpIn
	OpNotIn
	OpIsNull
	OpNotNull
)

// Predicate is a single-column predicate.
type Predicate struct {
	Field  FieldID `json:"field"`
	Op     Op      `json:"op"`
	Value  any     `json:"value,omitempty"`
	Values []any   `json:"values,omitempty"`
}

func (Predicate) exprNode() {}

// AndExpr is a conjunction.
type AndExpr struct{ Children []Expr }

func (AndExpr) exprNode() {}

// OrExpr is a disjunction.
type OrExpr struct{ Children []Expr }

func (OrExpr) exprNode() {}

// NotExpr negates a child predicate.
type NotExpr struct{ Child Expr }

func (NotExpr) exprNode() {}

// ConstantExpr is a useful sentinel. TrueExpr matches every row.
type ConstantExpr struct{ Value bool }

func (ConstantExpr) exprNode() {}

func Equal(field FieldID, value any) Expr { return Predicate{Field: field, Op: OpEqual, Value: value} }
func NotEqual(field FieldID, value any) Expr {
	return Predicate{Field: field, Op: OpNotEqual, Value: value}
}
func LessThan(field FieldID, value any) Expr {
	return Predicate{Field: field, Op: OpLessThan, Value: value}
}
func LessThanOrEqual(field FieldID, value any) Expr {
	return Predicate{Field: field, Op: OpLessThanOrEqual, Value: value}
}
func GreaterThan(field FieldID, value any) Expr {
	return Predicate{Field: field, Op: OpGreaterThan, Value: value}
}
func GreaterThanOrEqual(field FieldID, value any) Expr {
	return Predicate{Field: field, Op: OpGreaterThanOrEqual, Value: value}
}
func In(field FieldID, values ...any) Expr {
	return Predicate{Field: field, Op: OpIn, Values: append([]any(nil), values...)}
}
func NotIn(field FieldID, values ...any) Expr {
	return Predicate{Field: field, Op: OpNotIn, Values: append([]any(nil), values...)}
}
func IsNull(field FieldID) Expr  { return Predicate{Field: field, Op: OpIsNull} }
func NotNull(field FieldID) Expr { return Predicate{Field: field, Op: OpNotNull} }

func And(children ...Expr) Expr {
	return AndExpr{Children: append([]Expr(nil), children...)}
}
func Or(children ...Expr) Expr {
	return OrExpr{Children: append([]Expr(nil), children...)}
}
func Not(child Expr) Expr { return NotExpr{Child: child} }

// Between is inclusive on both ends.
func Between(field FieldID, lo, hi any) Expr {
	return And(GreaterThanOrEqual(field, lo), LessThanOrEqual(field, hi))
}

// Evaluate evaluates expr against a row. Missing fields are treated as null.
// SQL three-valued logic is reduced to "null predicates do not match", except
// for IsNull/NotNull.
func Evaluate(expr Expr, schema Schema, row Record) (bool, error) {
	if expr == nil {
		return true, nil
	}
	switch e := expr.(type) {
	case ConstantExpr:
		return e.Value, nil
	case AndExpr:
		for _, child := range e.Children {
			ok, err := Evaluate(child, schema, row)
			if err != nil {
				return false, err
			}
			if !ok {
				return false, nil
			}
		}
		return true, nil
	case OrExpr:
		for _, child := range e.Children {
			ok, err := Evaluate(child, schema, row)
			if err != nil {
				return false, err
			}
			if ok {
				return true, nil
			}
		}
		return false, nil
	case NotExpr:
		ok, err := Evaluate(e.Child, schema, row)
		if err != nil {
			return false, err
		}
		return !ok, nil
	case Predicate:
		f, ok := schema.Field(e.Field)
		if !ok {
			return false, fmt.Errorf("%w: filter references unknown field id %d", ErrSchema, e.Field)
		}
		v := row[e.Field]
		return evaluatePredicate(f.Type, e, v)
	default:
		return false, fmt.Errorf("iceberg: unsupported expression %T", expr)
	}
}

func evaluatePredicate(t Type, p Predicate, v any) (bool, error) {
	switch p.Op {
	case OpIsNull:
		return v == nil, nil
	case OpNotNull:
		return v != nil, nil
	}
	if v == nil {
		return false, nil
	}
	switch p.Op {
	case OpEqual:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c == 0, err
	case OpNotEqual:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c != 0, err
	case OpLessThan:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c < 0, err
	case OpLessThanOrEqual:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c <= 0, err
	case OpGreaterThan:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c > 0, err
	case OpGreaterThanOrEqual:
		c, err := CompareValues(t, v, p.Value)
		return err == nil && c >= 0, err
	case OpIn:
		for _, candidate := range p.Values {
			c, err := CompareValues(t, v, candidate)
			if err != nil {
				return false, err
			}
			if c == 0 {
				return true, nil
			}
		}
		return false, nil
	case OpNotIn:
		for _, candidate := range p.Values {
			c, err := CompareValues(t, v, candidate)
			if err != nil {
				return false, err
			}
			if c == 0 {
				return false, nil
			}
		}
		return true, nil
	default:
		return false, fmt.Errorf("iceberg: unknown predicate op %d", p.Op)
	}
}

// MayMatchRange reports whether any value in [lo, hi] (inclusive) could
// satisfy expr. containsNull says whether a null value is also possible.
// Unknown or unsupported cases return true: pruning is deliberately
// conservative and cannot drop matching rows.
func MayMatchRange(t Type, expr Expr, fieldID FieldID, lo, hi any, containsNull bool) bool {
	if expr == nil {
		return true
	}
	switch e := expr.(type) {
	case ConstantExpr:
		return e.Value
	case AndExpr:
		for _, child := range e.Children {
			if !MayMatchRange(t, child, fieldID, lo, hi, containsNull) {
				return false
			}
		}
		return true
	case OrExpr:
		for _, child := range e.Children {
			if MayMatchRange(t, child, fieldID, lo, hi, containsNull) {
				return true
			}
		}
		return false
	case NotExpr:
		// Negation can always be satisfied by a value outside the known
		// interval; do not prune.
		return true
	case Predicate:
		if e.Field != fieldID {
			return true
		}
		if e.Op == OpIsNull {
			return containsNull
		}
		if e.Op == OpNotNull {
			return lo != nil || hi != nil
		}
		if lo == nil && hi == nil {
			// A null partition/source value never satisfies a non-null
			// comparison. This is exact for all monotonic transforms.
			return false
		}
		if lo == nil || hi == nil {
			return true
		}
		cmp := func(a, b any) (int, bool) {
			c, err := CompareValues(t, a, b)
			return c, err == nil
		}
		switch e.Op {
		case OpEqual:
			cLo, ok1 := cmp(lo, e.Value)
			cHi, ok2 := cmp(hi, e.Value)
			if !ok1 || !ok2 {
				return true
			}
			return cLo <= 0 && cHi >= 0
		case OpNotEqual:
			cLo, ok1 := cmp(lo, e.Value)
			cHi, ok2 := cmp(hi, e.Value)
			if !ok1 || !ok2 {
				return true
			}
			// [x, x] cannot satisfy v != x.
			return !(cLo == 0 && cHi == 0)
		case OpLessThan:
			cLo, ok := cmp(lo, e.Value)
			return !ok || cLo < 0
		case OpLessThanOrEqual:
			cLo, ok := cmp(lo, e.Value)
			return !ok || cLo <= 0
		case OpGreaterThan:
			cHi, ok := cmp(hi, e.Value)
			return !ok || cHi > 0
		case OpGreaterThanOrEqual:
			cHi, ok := cmp(hi, e.Value)
			return !ok || cHi >= 0
		case OpIn:
			hadError := false
			for _, candidate := range e.Values {
				cLo, ok1 := cmp(lo, candidate)
				cHi, ok2 := cmp(hi, candidate)
				if !ok1 || !ok2 {
					hadError = true
					continue
				}
				if cLo <= 0 && cHi >= 0 {
					return true
				}
			}
			return hadError
		case OpNotIn:
			// Only prune when the interval is a single value contained in
			// the exclusion set.
			cLo, ok1 := cmp(lo, hi)
			if !ok1 || cLo != 0 {
				return true
			}
			for _, candidate := range e.Values {
				c, ok := cmp(lo, candidate)
				if ok && c == 0 {
					return false
				}
			}
			return true
		default:
			return true
		}
	default:
		return true
	}
}

// MayMatchPartition reports whether a data file in partition may contain a
// row satisfying expr. partition is keyed by partition field ID. This is the
// key routine for scanning files written under historical partition specs.
func MayMatchPartition(schema Schema, spec PartitionSpec, partition map[FieldID]any, expr Expr) bool {
	if expr == nil {
		return true
	}
	for _, pf := range spec.Fields {
		src, ok := schema.Field(pf.SourceID)
		if !ok {
			continue
		}
		part, present := partition[pf.FieldID]
		if !present {
			continue
		}
		if part == nil {
			if !MayMatchRange(src.Type, expr, pf.SourceID, nil, nil, true) {
				return false
			}
			continue
		}
		lo, hi, ok := pf.Transform.SourceRange(src.Type, part)
		if !ok {
			continue
		}
		if !MayMatchRange(src.Type, expr, pf.SourceID, lo, hi, false) {
			return false
		}
	}
	return true
}
