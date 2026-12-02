package qstats

import "fmt"

// Op enumerates the supported predicate operators.
type Op int

const (
	// OpEq is ordinary equality: col = value.
	OpEq Op = iota
	// OpNe is ordinary inequality: col <> value (NULLs do not match).
	OpNe
	// OpLt / OpLe / OpGt / OpGe are ordered range comparisons.
	OpLt
	OpLe
	OpGt
	OpGe
	// OpIn is col IN (values...).
	OpIn
	// OpIsNull is col IS NULL.
	OpIsNull
	// OpIsNotNull is col IS NOT NULL.
	OpIsNotNull
	// OpNotDistinctFrom is the null-safe equality col IS NOT DISTINCT FROM value.
	OpNotDistinctFrom
	// OpDistinctFrom is the null-safe inequality col IS DISTINCT FROM value.
	OpDistinctFrom
	// OpBetween is col BETWEEN lo AND hi (inclusive).
	OpBetween
	// OpColNotDistinct is col1 IS NOT DISTINCT FROM col2.
	OpColNotDistinct
	// OpColDistinct is col1 IS DISTINCT FROM col2.
	OpColDistinct
)

// String returns the SQL-ish operator name.
func (o Op) String() string {
	switch o {
	case OpEq:
		return "="
	case OpNe:
		return "<>"
	case OpLt:
		return "<"
	case OpLe:
		return "<="
	case OpGt:
		return ">"
	case OpGe:
		return ">="
	case OpIn:
		return "IN"
	case OpIsNull:
		return "IS NULL"
	case OpIsNotNull:
		return "IS NOT NULL"
	case OpNotDistinctFrom:
		return "IS NOT DISTINCT FROM"
	case OpDistinctFrom:
		return "IS DISTINCT FROM"
	case OpBetween:
		return "BETWEEN"
	case OpColNotDistinct:
		return "IS NOT DISTINCT FROM (col)"
	case OpColDistinct:
		return "IS DISTINCT FROM (col)"
	default:
		return fmt.Sprintf("Op(%d)", int(o))
	}
}

// Atom is a leaf predicate. A column predicate uses Column plus Value/Values/
// Lo/Hi. A cross-column null-safe comparison uses Column and Column2.
type Atom struct {
	Column  string
	Op      Op
	Value   any
	Values  []any
	Lo      any
	Hi      any
	Column2 string
}

// PredKind identifies the node kind of a Predicate tree.
type PredKind int

const (
	PredAtom PredKind = iota
	PredAnd
	PredOr
	PredNot
)

// Pred is a predicate tree: an Atom leaf or an And/Or/Not node.
type Pred struct {
	Kind PredKind
	Atom *Atom
	Args []*Pred
}

func atom(a *Atom) *Pred { return &Pred{Kind: PredAtom, Atom: a} }

// Eq builds col = value. Passing nil models SQL three-valued equality with
// NULL and yields a zero selectivity; use IsNull for NULL tests.
func Eq(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpEq, Value: value})
}

// Ne builds col <> value.
func Ne(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpNe, Value: value})
}

// Lt builds col < value.
func Lt(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpLt, Value: value})
}

// Le builds col <= value.
func Le(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpLe, Value: value})
}

// Gt builds col > value.
func Gt(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpGt, Value: value})
}

// Ge builds col >= value.
func Ge(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpGe, Value: value})
}

// In builds col IN (values...).
func In(column string, values ...any) *Pred {
	return atom(&Atom{Column: column, Op: OpIn, Values: values})
}

// Between builds col BETWEEN lo AND hi (both inclusive).
func Between(column string, lo, hi any) *Pred {
	return atom(&Atom{Column: column, Op: OpBetween, Lo: lo, Hi: hi})
}

// IsNull builds col IS NULL.
func IsNull(column string) *Pred {
	return atom(&Atom{Column: column, Op: OpIsNull})
}

// IsNotNull builds col IS NOT NULL.
func IsNotNull(column string) *Pred {
	return atom(&Atom{Column: column, Op: OpIsNotNull})
}

// NotDistinctFrom builds col IS NOT DISTINCT FROM value (null-safe equality).
// NotDistinctFrom(column, nil) is equivalent to IsNull(column).
func NotDistinctFrom(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpNotDistinctFrom, Value: value})
}

// DistinctFrom builds col IS DISTINCT FROM value (null-safe inequality).
// DistinctFrom(column, nil) is equivalent to IsNotNull(column).
func DistinctFrom(column string, value any) *Pred {
	return atom(&Atom{Column: column, Op: OpDistinctFrom, Value: value})
}

// ColNotDistinct builds col1 IS NOT DISTINCT FROM col2.
func ColNotDistinct(col1, col2 string) *Pred {
	return atom(&Atom{Column: col1, Column2: col2, Op: OpColNotDistinct})
}

// ColDistinct builds col1 IS DISTINCT FROM col2.
func ColDistinct(col1, col2 string) *Pred {
	return atom(&Atom{Column: col1, Column2: col2, Op: OpColDistinct})
}

// And builds a conjunction. Multiple arguments are flattened by the estimator.
func And(preds ...*Pred) *Pred {
	return &Pred{Kind: PredAnd, Args: preds}
}

// Or builds a disjunction.
func Or(preds ...*Pred) *Pred {
	return &Pred{Kind: PredOr, Args: preds}
}

// Not builds a negation.
func Not(p *Pred) *Pred {
	return &Pred{Kind: PredNot, Args: []*Pred{p}}
}

// String renders a compact SQL-like representation (mainly for debugging).
func (p *Pred) String() string {
	if p == nil {
		return "<nil>"
	}
	switch p.Kind {
	case PredAtom:
		return p.Atom.String()
	case PredNot:
		return "NOT (" + p.Args[0].String() + ")"
	case PredAnd:
		s := ""
		for i, a := range p.Args {
			if i > 0 {
				s += " AND "
			}
			s += "(" + a.String() + ")"
		}
		return s
	case PredOr:
		s := ""
		for i, a := range p.Args {
			if i > 0 {
				s += " OR "
			}
			s += "(" + a.String() + ")"
		}
		return s
	}
	return "?"
}

// String renders an atom.
func (a *Atom) String() string {
	if a == nil {
		return "<nil atom>"
	}
	switch a.Op {
	case OpIn:
		return fmt.Sprintf("%s IN %v", a.Column, a.Values)
	case OpBetween:
		return fmt.Sprintf("%s BETWEEN %v AND %v", a.Column, a.Lo, a.Hi)
	case OpIsNull, OpIsNotNull:
		return fmt.Sprintf("%s %s", a.Column, a.Op)
	case OpColNotDistinct, OpColDistinct:
		return fmt.Sprintf("%s %s %s", a.Column, a.Op, a.Column2)
	default:
		return fmt.Sprintf("%s %s %v", a.Column, a.Op, a.Value)
	}
}
