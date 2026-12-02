// Package datalog implements a stratified Datalog compiler and evaluator.
//
// The pipeline is: parse or construct rules, check range-restriction (safety),
// build the predicate dependency graph, decompose it with Tarjan's SCC
// algorithm, reject SCCs traversed by a negative edge, and evaluate the
// resulting strata either naively or with the semi-naive fixpoint algorithm.
package datalog

import (
	"errors"
	"fmt"
	"strings"
)

// ErrUnsafe wraps every rule-safety (range-restriction) failure.
var ErrUnsafe = errors.New("unsafe rule")

// ErrNonStratifiable wraps every failure caused by a recursive cycle that
// crosses a negative dependency edge.
var ErrNonStratifiable = errors.New("non-stratifiable program")

// Term is a variable or a constant used inside atoms and constraints.
type Term interface {
	term()
	String() string
}

// Variable is a logic variable, conventionally written with an upper-case
// initial letter in the parser.
type Variable string

// Constant is a ground value: numbers, strings or any comparable Go value.
type Constant struct {
	Value Value
}

func (Variable) term() {}
func (Constant) term() {}

// V builds a Variable term.
func V(name string) Term { return Variable(name) }

// C builds a Constant term.
func C(value Value) Term { return Constant{Value: value} }

func (v Variable) String() string { return string(v) }

func (c Constant) String() string { return fmt.Sprintf("%v", c.Value) }

// Atom is a predicate application such as edge(X, "a").
type Atom struct {
	Pred string
	Args []Term
}

// NewAtom builds an Atom from a predicate name and argument terms.
func NewAtom(pred string, args ...Term) Atom {
	return Atom{Pred: pred, Args: args}
}

func (a Atom) String() string {
	parts := make([]string, len(a.Args))
	for i, arg := range a.Args {
		parts[i] = arg.String()
	}
	return a.Pred + "(" + strings.Join(parts, ", ") + ")"
}

// Literal is a possibly negated atom.
type Literal struct {
	Atom
	Negated bool
}

func (l Literal) String() string {
	if l.Negated {
		return "!" + l.Atom.String()
	}
	return l.Atom.String()
}

// Op identifies a built-in comparison operator.
type Op int

const (
	OpEq Op = iota
	OpNe
	OpLt
	OpLe
	OpGt
	OpGe
)

func (op Op) String() string {
	switch op {
	case OpEq:
		return "="
	case OpNe:
		return "!="
	case OpLt:
		return "<"
	case OpLe:
		return "<="
	case OpGt:
		return ">"
	case OpGe:
		return ">="
	default:
		return "?"
	}
}

// Constraint is an equality or inequality built-in, e.g. X != Y or X < 10.
type Constraint struct {
	Left  Term
	Op    Op
	Right Term
}

func (c Constraint) String() string {
	return fmt.Sprintf("%s %s %s", c.Left, c.Op, c.Right)
}

// Rule is a Datalog clause: Head :- Body, Constraints. A bodyless rule is a
// ground fact.
type Rule struct {
	Head        Atom
	Body        []Literal
	Constraints []Constraint
}

func (r Rule) String() string {
	if len(r.Body) == 0 && len(r.Constraints) == 0 {
		return r.Head.String() + "."
	}
	parts := make([]string, 0, len(r.Body)+len(r.Constraints))
	for _, lit := range r.Body {
		parts = append(parts, lit.String())
	}
	for _, c := range r.Constraints {
		parts = append(parts, c.String())
	}
	return r.Head.String() + " :- " + strings.Join(parts, ", ") + "."
}

// Program is a collection of rules.
type Program struct {
	Rules []Rule
}

// Compile is the validation and stratification entry point.
func (p *Program) Compile() (*Compiled, error) {
	return Compile(p.Rules)
}

func termVariables(t Term, set map[string]bool) {
	if v, ok := t.(Variable); ok {
		set[string(v)] = true
	}
}

func atomVariables(a Atom, set map[string]bool) {
	for _, arg := range a.Args {
		termVariables(arg, set)
	}
}

func missingVariables(required map[string]bool, bounded map[string]bool) []string {
	var missing []string
	for name := range required {
		if !bounded[name] {
			missing = append(missing, name)
		}
	}
	sortStrings(missing)
	return missing
}

func sortStrings(s []string) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j-1] > s[j]; j-- {
			s[j-1], s[j] = s[j], s[j-1]
		}
	}
}
