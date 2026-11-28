package cascades

import (
	"fmt"
	"math"
	"sort"
	"strconv"
	"strings"
)

// PredicateKind identifies a boolean or comparison predicate.
type PredicateKind int

const (
	PredTrue PredicateKind = iota
	PredFalse
	PredEq
	PredNe
	PredLt
	PredLe
	PredGt
	PredGe
	PredAnd
	PredOr
	PredNot
	PredIsNull
	PredIsNotNull
)

func (k PredicateKind) String() string {
	switch k {
	case PredTrue:
		return "true"
	case PredFalse:
		return "false"
	case PredEq:
		return "="
	case PredNe:
		return "<>"
	case PredLt:
		return "<"
	case PredLe:
		return "<="
	case PredGt:
		return ">"
	case PredGe:
		return ">="
	case PredAnd:
		return "AND"
	case PredOr:
		return "OR"
	case PredNot:
		return "NOT"
	case PredIsNull:
		return "IS NULL"
	case PredIsNotNull:
		return "IS NOT NULL"
	default:
		return fmt.Sprintf("pred(%d)", int(k))
	}
}

// OperandKind distinguishes column and literal comparison operands.
type OperandKind int

const (
	OperandColumn OperandKind = iota
	OperandLiteral
)

// Operand is one side of a comparison.
type Operand struct {
	Kind   OperandKind
	Column ColumnRef
	Value  any
}

func columnOperand(c ColumnRef) Operand { return Operand{Kind: OperandColumn, Column: c} }
func literalOperand(v any) Operand      { return Operand{Kind: OperandLiteral, Value: v} }

// Predicate is a scalar predicate tree. Comparisons use LeftOperand and
// RightOperand; boolean operators use Left and Right.
type Predicate struct {
	Kind         PredicateKind
	Left         *Predicate
	Right        *Predicate
	LeftOperand  Operand
	RightOperand Operand
}

func toOperand(v any) Operand {
	switch x := v.(type) {
	case ColumnRef:
		return columnOperand(x)
	case *ColumnRef:
		if x != nil {
			return columnOperand(*x)
		}
	case Operand:
		return x
	}
	return literalOperand(v)
}

func compare(kind PredicateKind, left, right any) *Predicate {
	return &Predicate{Kind: kind, LeftOperand: toOperand(left), RightOperand: toOperand(right)}
}

func Eq(left, right any) *Predicate { return compare(PredEq, left, right) }
func Ne(left, right any) *Predicate { return compare(PredNe, left, right) }
func Lt(left, right any) *Predicate { return compare(PredLt, left, right) }
func Le(left, right any) *Predicate { return compare(PredLe, left, right) }
func Gt(left, right any) *Predicate { return compare(PredGt, left, right) }
func Ge(left, right any) *Predicate { return compare(PredGe, left, right) }

// ConstEq compares a column with a constant.
func ConstEq(column ColumnRef, value any) *Predicate { return Eq(column, value) }

// True and False are useful for constructing rule results.
func True() *Predicate  { return &Predicate{Kind: PredTrue} }
func False() *Predicate { return &Predicate{Kind: PredFalse} }

// And combines predicates, flattening AND nodes and dropping True/nil.
func And(predicates ...*Predicate) *Predicate {
	var parts []*Predicate
	var add func(*Predicate)
	add = func(p *Predicate) {
		if p == nil || p.Kind == PredTrue {
			return
		}
		if p.Kind == PredAnd {
			add(p.Left)
			add(p.Right)
			return
		}
		parts = append(parts, p)
	}
	for _, p := range predicates {
		add(p)
	}
	if len(parts) == 0 {
		return nil
	}
	if len(parts) == 1 {
		return parts[0]
	}
	sort.SliceStable(parts, func(i, j int) bool { return parts[i].canonical() < parts[j].canonical() })
	out := parts[0]
	for _, p := range parts[1:] {
		out = &Predicate{Kind: PredAnd, Left: out, Right: p}
	}
	return out
}

// Or combines predicates, flattening OR nodes and dropping False/nil.
func Or(predicates ...*Predicate) *Predicate {
	var parts []*Predicate
	var add func(*Predicate)
	add = func(p *Predicate) {
		if p == nil || p.Kind == PredFalse {
			return
		}
		if p.Kind == PredOr {
			add(p.Left)
			add(p.Right)
			return
		}
		parts = append(parts, p)
	}
	for _, p := range predicates {
		add(p)
	}
	if len(parts) == 0 {
		return nil
	}
	if len(parts) == 1 {
		return parts[0]
	}
	sort.SliceStable(parts, func(i, j int) bool { return parts[i].canonical() < parts[j].canonical() })
	out := parts[0]
	for _, p := range parts[1:] {
		out = &Predicate{Kind: PredOr, Left: out, Right: p}
	}
	return out
}

func Not(p *Predicate) *Predicate {
	if p == nil {
		return nil
	}
	return &Predicate{Kind: PredNot, Left: p}
}

func IsNull(column ColumnRef) *Predicate {
	return &Predicate{Kind: PredIsNull, LeftOperand: columnOperand(column)}
}

func IsNotNull(column ColumnRef) *Predicate {
	return &Predicate{Kind: PredIsNotNull, LeftOperand: columnOperand(column)}
}

func (p *Predicate) String() string {
	if p == nil {
		return "true"
	}
	switch p.Kind {
	case PredTrue, PredFalse:
		return p.Kind.String()
	case PredAnd, PredOr:
		return "(" + p.Left.String() + " " + p.Kind.String() + " " + p.Right.String() + ")"
	case PredNot:
		return "NOT (" + p.Left.String() + ")"
	case PredIsNull, PredIsNotNull:
		return p.LeftOperand.Column.String() + " " + p.Kind.String()
	default:
		return operandString(p.LeftOperand) + " " + p.Kind.String() + " " + operandString(p.RightOperand)
	}
}

func operandString(o Operand) string {
	if o.Kind == OperandColumn {
		return o.Column.String()
	}
	return literalString(o.Value)
}

func literalString(v any) string {
	switch x := v.(type) {
	case string:
		return strconv.Quote(x)
	default:
		return fmt.Sprint(v)
	}
}

func operandCanonical(o Operand) string {
	if o.Kind == OperandColumn {
		return "c:" + o.Column.String()
	}
	return "v:" + fmt.Sprintf("%T:%v", o.Value, o.Value)
}

func (p *Predicate) canonical() string {
	if p == nil {
		return "T"
	}
	switch p.Kind {
	case PredTrue:
		return "T"
	case PredFalse:
		return "F"
	case PredAnd, PredOr:
		parts := []string{p.Left.canonical(), p.Right.canonical()}
		sort.Strings(parts)
		return p.Kind.String() + "(" + strings.Join(parts, ",") + ")"
	case PredNot:
		return "NOT(" + p.Left.canonical() + ")"
	case PredIsNull, PredIsNotNull:
		return p.Kind.String() + "(" + operandCanonical(p.LeftOperand) + ")"
	default:
		a, b := operandCanonical(p.LeftOperand), operandCanonical(p.RightOperand)
		if p.Kind == PredEq || p.Kind == PredNe {
			if b < a {
				a, b = b, a
			}
		}
		return p.Kind.String() + "(" + a + "," + b + ")"
	}
}

// Canonical returns a stable string suitable for fingerprints and tests.
func (p *Predicate) Canonical() string { return p.canonical() }

// Conjuncts flattens a predicate's top-level AND nodes. A nil predicate
// returns an empty slice.
func (p *Predicate) Conjuncts() []*Predicate {
	if p == nil {
		return nil
	}
	var out []*Predicate
	var visit func(*Predicate)
	visit = func(n *Predicate) {
		if n == nil || n.Kind == PredTrue {
			return
		}
		if n.Kind == PredAnd {
			visit(n.Left)
			visit(n.Right)
			return
		}
		out = append(out, n)
	}
	visit(p)
	return out
}

// References returns all column references used by the predicate.
func (p *Predicate) References() []ColumnRef {
	if p == nil {
		return nil
	}
	seen := make(map[ColumnRef]bool)
	var out []ColumnRef
	var addOperand func(Operand)
	addOperand = func(o Operand) {
		if o.Kind == OperandColumn && !seen[o.Column] {
			seen[o.Column] = true
			out = append(out, o.Column)
		}
	}
	var visit func(*Predicate)
	visit = func(n *Predicate) {
		if n == nil {
			return
		}
		switch n.Kind {
		case PredAnd, PredOr:
			visit(n.Left)
			visit(n.Right)
		case PredNot:
			visit(n.Left)
		case PredTrue, PredFalse:
		default:
			addOperand(n.LeftOperand)
			addOperand(n.RightOperand)
		}
	}
	visit(p)
	return out
}

func (p *Predicate) referencesOnly(columns map[ColumnRef]bool) bool {
	refs := p.References()
	if len(refs) == 0 {
		return true
	}
	for _, ref := range refs {
		if !columnAvailable(columns, ref) {
			return false
		}
	}
	return true
}

func (p *Predicate) referencesAnyTable(tables map[string]bool) bool {
	for _, ref := range p.References() {
		if ref.Table == "" || tables[ref.Table] {
			return true
		}
	}
	return false
}

func columnAvailable(columns map[ColumnRef]bool, ref ColumnRef) bool {
	if columns[ref] {
		return true
	}
	for c := range columns {
		if c.Column == ref.Column && (ref.Table == "" || c.Table == ref.Table) {
			return true
		}
	}
	return false
}

func numeric(v any) (float64, bool) {
	switch x := v.(type) {
	case int:
		return float64(x), true
	case int8:
		return float64(x), true
	case int16:
		return float64(x), true
	case int32:
		return float64(x), true
	case int64:
		return float64(x), true
	case uint:
		return float64(x), true
	case uint8:
		return float64(x), true
	case uint16:
		return float64(x), true
	case uint32:
		return float64(x), true
	case uint64:
		return float64(x), true
	case float32:
		return float64(x), true
	case float64:
		return x, true
	case string:
		f, err := strconv.ParseFloat(x, 64)
		return f, err == nil
	default:
		return 0, false
	}
}

func operandsEqual(a, b Operand) bool {
	if a.Kind != b.Kind {
		return false
	}
	if a.Kind == OperandColumn {
		return a.Column == b.Column
	}
	return fmt.Sprintf("%T:%v", a.Value, a.Value) == fmt.Sprintf("%T:%v", b.Value, b.Value)
}

func estimateSelectivity(p *Predicate, s Stats) float64 {
	if p == nil || p.Kind == PredTrue {
		return 1
	}
	switch p.Kind {
	case PredFalse:
		return 0
	case PredAnd:
		return clamp01(estimateSelectivity(p.Left, s) * estimateSelectivity(p.Right, s))
	case PredOr:
		a := estimateSelectivity(p.Left, s)
		b := estimateSelectivity(p.Right, s)
		return clamp01(1 - (1-a)*(1-b))
	case PredNot:
		return clamp01(1 - estimateSelectivity(p.Left, s))
	case PredIsNull:
		if cs, ok := s.Column(p.LeftOperand.Column); ok {
			if cs.NullFraction > 0 {
				return clamp01(cs.NullFraction)
			}
		}
		return 0.1
	case PredIsNotNull:
		if cs, ok := s.Column(p.LeftOperand.Column); ok && cs.NullFraction > 0 {
			return clamp01(1 - cs.NullFraction)
		}
		return 0.9
	case PredEq, PredNe, PredLt, PredLe, PredGt, PredGe:
		return comparisonSelectivity(p, s)
	default:
		return 0.5
	}
}

// Selectivity estimates the fraction of rows in s satisfying p.
func (p *Predicate) Selectivity(s Stats) float64 {
	return estimateSelectivity(p, s)
}

func comparisonSelectivity(p *Predicate, s Stats) float64 {
	l, r := p.LeftOperand, p.RightOperand
	leftStats, leftOK := s.Column(l.Column)
	rightStats, rightOK := s.Column(r.Column)
	if l.Kind == OperandColumn && r.Kind == OperandColumn {
		if operandsEqual(l, r) {
			if p.Kind == PredEq || p.Kind == PredLe || p.Kind == PredGe {
				return 1
			}
			return 0
		}
		ld, rd := defaultColumnStats().Distinct, defaultColumnStats().Distinct
		if leftOK && leftStats.Distinct > 0 {
			ld = leftStats.Distinct
		}
		if rightOK && rightStats.Distinct > 0 {
			rd = rightStats.Distinct
		}
		switch p.Kind {
		case PredEq:
			return clamp01(1 / math.Max(ld, rd))
		case PredNe:
			return clamp01(1 - 1/math.Max(ld, rd))
		default:
			return 1.0 / 3.0
		}
	}
	var cs ColumnStats
	var ok bool
	var lit any
	columnOnLeft := l.Kind == OperandColumn
	if columnOnLeft {
		cs, ok = s.Column(l.Column)
		lit = r.Value
	} else {
		cs, ok = s.Column(r.Column)
		lit = l.Value
	}
	if !ok {
		cs = defaultColumnStats()
	}
	ndv := cs.Distinct
	if ndv <= 0 {
		ndv = defaultColumnStats().Distinct
	}
	switch p.Kind {
	case PredEq:
		return clamp01(1 / ndv)
	case PredNe:
		return clamp01(1 - 1/ndv)
	}
	value, valueOK := numeric(lit)
	if valueOK && cs.Max > cs.Min {
		var frac float64
		switch {
		case p.Kind == PredLt:
			frac = (value - cs.Min) / (cs.Max - cs.Min)
		case p.Kind == PredLe:
			frac = (value - cs.Min) / (cs.Max - cs.Min)
		case p.Kind == PredGt:
			frac = (cs.Max - value) / (cs.Max - cs.Min)
		case p.Kind == PredGe:
			frac = (cs.Max - value) / (cs.Max - cs.Min)
		}
		if !columnOnLeft && (p.Kind == PredLt || p.Kind == PredLe) {
			frac = 1 - frac
		}
		return clamp01(frac)
	}
	return 1.0 / 3.0
}

func clamp01(v float64) float64 {
	if math.IsNaN(v) || v < 0 {
		return 0
	}
	if v > 1 {
		return 1
	}
	return v
}
