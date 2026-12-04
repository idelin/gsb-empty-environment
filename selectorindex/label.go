package selectorindex

import (
	"errors"
	"fmt"
	"sort"
	"strings"
)

// LabelOperator identifies a Kubernetes label selector operator.
type LabelOperator string

const (
	LabelOpEqual        LabelOperator = "="
	LabelOpDoubleEqual  LabelOperator = "=="
	LabelOpNotEqual     LabelOperator = "!="
	LabelOpIn           LabelOperator = "in"
	LabelOpNotIn        LabelOperator = "notin"
	LabelOpExists       LabelOperator = "exists"
	LabelOpDoesNotExist LabelOperator = "!"
)

// ErrContradictory is wrapped by ContradictionError when a selector is
// semantically unable to match any object.
var ErrContradictory = errors.New("selectorindex: contradictory selector")

// LabelRequirement is one parsed conjunction term of a LabelSelector.
type LabelRequirement struct {
	Key      LabelKey
	Operator LabelOperator
	Values   []string
	Position int
}

// String renders the requirement in canonical selector syntax.
func (r LabelRequirement) String() string {
	key := r.Key.String()
	switch r.Operator {
	case LabelOpExists:
		return key
	case LabelOpDoesNotExist:
		return "!" + key
	case LabelOpIn:
		return fmt.Sprintf("%s in (%s)", key, strings.Join(r.Values, ", "))
	case LabelOpNotIn:
		return fmt.Sprintf("%s notin (%s)", key, strings.Join(r.Values, ", "))
	case LabelOpEqual, LabelOpDoubleEqual, LabelOpNotEqual:
		return key + string(r.Operator) + r.Values[0]
	default:
		return key
	}
}

// Contradiction describes an unsatisfiable group of requirements on one key.
type Contradiction struct {
	Key                string
	RequirementIndexes []int
	Reason             string
}

func (c Contradiction) String() string {
	return fmt.Sprintf("key %q: %s", c.Key, c.Reason)
}

// ContradictionError is returned by ParseLabelSelectorChecked for a syntactically
// valid but impossible selector. The parsed selector is still returned.
type ContradictionError struct {
	Contradictions []Contradiction
}

func (e *ContradictionError) Error() string {
	parts := make([]string, 0, len(e.Contradictions))
	for _, contradiction := range e.Contradictions {
		parts = append(parts, contradiction.String())
	}
	return ErrContradictory.Error() + ": " + strings.Join(parts, "; ")
}

// Unwrap enables errors.Is(err, ErrContradictory).
func (e *ContradictionError) Unwrap() error { return ErrContradictory }

// LabelSelector is a parsed conjunction of Kubernetes label requirements.
type LabelSelector struct {
	raw            string
	Requirements   []LabelRequirement
	contradictory  bool
	contradictions []Contradiction
}

// ParseLabelSelector parses a Kubernetes-compatible label selector. Syntax and
// key/value validation failures are returned as errors. Contradictory
// selectors are returned successfully with IsContradictory set and always
// match nothing, matching the behavior of a conjunction that cannot be true.
func ParseLabelSelector(input string) (*LabelSelector, error) {
	if strings.TrimSpace(input) == "" {
		return &LabelSelector{raw: input}, nil
	}

	parser := &tokenParser{tokens: tokenizeSelector(input)}
	requirements := make([]LabelRequirement, 0, 4)
	for {
		if parser.peek().kind == tokenEOF {
			break
		}
		requirement, err := parseLabelRequirement(parser)
		if err != nil {
			return nil, err
		}
		requirements = append(requirements, requirement)

		if parser.peek().kind == tokenComma {
			parser.next()
			if parser.peek().kind == tokenEOF {
				return nil, parseErrorf(parser.peek().pos, "selector must not end with a comma")
			}
			continue
		}
		if parser.peek().kind != tokenEOF {
			tok := parser.peek()
			return nil, parseErrorf(tok.pos, "unexpected token %q after requirement", tok.text)
		}
	}

	selector := &LabelSelector{raw: input, Requirements: requirements}
	selector.contradictions = detectContradictions(requirements)
	selector.contradictory = len(selector.contradictions) > 0
	return selector, nil
}

// ParseLabelSelectorChecked behaves like ParseLabelSelector but returns a
// ContradictionError when semantic contradiction detection finds an impossible
// conjunction. The selector is returned alongside the error.
func ParseLabelSelectorChecked(input string) (*LabelSelector, error) {
	selector, err := ParseLabelSelector(input)
	if err != nil {
		return selector, err
	}
	if selector.IsContradictory() {
		return selector, &ContradictionError{Contradictions: selector.Contradictions()}
	}
	return selector, nil
}

// Raw returns the original selector text.
func (s *LabelSelector) Raw() string {
	if s == nil {
		return ""
	}
	return s.raw
}

// Clone copies the selector and its requirement value/index slices.
func (s *LabelSelector) Clone() *LabelSelector {
	if s == nil {
		return nil
	}
	requirements := make([]LabelRequirement, len(s.Requirements))
	for i, requirement := range s.Requirements {
		requirement.Values = append([]string(nil), requirement.Values...)
		requirements[i] = requirement
	}
	contradictions := make([]Contradiction, len(s.contradictions))
	for i, contradiction := range s.contradictions {
		contradiction.RequirementIndexes = append([]int(nil), contradiction.RequirementIndexes...)
		contradictions[i] = contradiction
	}
	return &LabelSelector{
		raw:            s.raw,
		Requirements:   requirements,
		contradictory:  s.contradictory,
		contradictions: contradictions,
	}
}

// String reconstructs canonical selector text.
func (s *LabelSelector) String() string {
	if s == nil || len(s.Requirements) == 0 {
		return ""
	}
	parts := make([]string, 0, len(s.Requirements))
	for _, requirement := range s.Requirements {
		parts = append(parts, requirement.String())
	}
	return strings.Join(parts, ",")
}

// IsContradictory reports whether the conjunction is statically impossible.
func (s *LabelSelector) IsContradictory() bool {
	return s != nil && s.contradictory
}

// Contradictions returns the detected unsatisfiable key groups.
func (s *LabelSelector) Contradictions() []Contradiction {
	if s == nil {
		return nil
	}
	result := make([]Contradiction, len(s.contradictions))
	copy(result, s.contradictions)
	return result
}

// Matches evaluates the selector against a label map using Kubernetes
// semantics. A nil selector matches every object.
func (s *LabelSelector) Matches(labels map[string]string) bool {
	if s == nil {
		return true
	}
	if s.contradictory {
		return false
	}
	for i := range s.Requirements {
		if !s.Requirements[i].matches(labels) {
			return false
		}
	}
	return true
}

func (r LabelRequirement) matches(labels map[string]string) bool {
	key := r.Key.String()
	switch r.Operator {
	case LabelOpEqual, LabelOpDoubleEqual:
		value, ok := labels[key]
		return ok && value == r.Values[0]
	case LabelOpNotEqual:
		value, ok := labels[key]
		return ok && value != r.Values[0]
	case LabelOpIn:
		value, ok := labels[key]
		return ok && containsString(r.Values, value)
	case LabelOpNotIn:
		value, ok := labels[key]
		if !ok {
			return true
		}
		return !containsString(r.Values, value)
	case LabelOpExists:
		_, ok := labels[key]
		return ok
	case LabelOpDoesNotExist:
		_, ok := labels[key]
		return !ok
	default:
		return false
	}
}

func parseLabelRequirement(parser *tokenParser) (LabelRequirement, error) {
	first := parser.next()
	if first.kind == tokenBang {
		keyToken := parser.next()
		if keyToken.kind != tokenIdent {
			return LabelRequirement{}, parseErrorf(keyToken.pos, "expected label key after '!'")
		}
		key, err := ParseLabelKey(keyToken.text)
		if err != nil {
			return LabelRequirement{}, err
		}
		if next := parser.peek(); next.kind != tokenComma && next.kind != tokenEOF {
			return LabelRequirement{}, parseErrorf(next.pos, "unexpected token %q after existence requirement", next.text)
		}
		return LabelRequirement{Key: key, Operator: LabelOpDoesNotExist, Position: first.pos}, nil
	}

	if first.kind != tokenIdent {
		return LabelRequirement{}, parseErrorf(first.pos, "expected label key")
	}
	key, err := ParseLabelKey(first.text)
	if err != nil {
		return LabelRequirement{}, err
	}

	operatorToken := parser.peek()
	switch operatorToken.kind {
	case tokenEOF, tokenComma:
		return LabelRequirement{Key: key, Operator: LabelOpExists, Position: first.pos}, nil
	case tokenEq, tokenDoubleEq:
		parser.next()
		value, err := parseLabelValue(parser)
		if err != nil {
			return LabelRequirement{}, err
		}
		operator := LabelOpEqual
		if operatorToken.kind == tokenDoubleEq {
			operator = LabelOpDoubleEqual
		}
		return LabelRequirement{Key: key, Operator: operator, Values: []string{value}, Position: first.pos}, nil
	case tokenNotEq:
		parser.next()
		value, err := parseLabelValue(parser)
		if err != nil {
			return LabelRequirement{}, err
		}
		return LabelRequirement{Key: key, Operator: LabelOpNotEqual, Values: []string{value}, Position: first.pos}, nil
	case tokenIdent:
		if operatorToken.text != "in" && operatorToken.text != "notin" {
			return LabelRequirement{}, parseErrorf(operatorToken.pos, "expected operator after key %q", key.String())
		}
		parser.next()
		values, err := parseLabelValueSet(parser)
		if err != nil {
			return LabelRequirement{}, err
		}
		operator := LabelOpIn
		if operatorToken.text == "notin" {
			operator = LabelOpNotIn
		}
		return LabelRequirement{Key: key, Operator: operator, Values: values, Position: first.pos}, nil
	default:
		return LabelRequirement{}, parseErrorf(operatorToken.pos, "expected selector operator after key %q", key.String())
	}
}

func parseLabelValue(parser *tokenParser) (string, error) {
	tok := parser.peek()
	if tok.kind == tokenIdent {
		parser.next()
		if err := ValidateLabelValue(tok.text); err != nil {
			return "", &ParseError{Position: tok.pos, Message: err.Error()}
		}
		return tok.text, nil
	}
	if tok.kind == tokenComma || tok.kind == tokenEOF {
		return "", nil
	}
	return "", parseErrorf(tok.pos, "expected label value")
}

func parseLabelValueSet(parser *tokenParser) ([]string, error) {
	open := parser.next()
	if open.kind != tokenLParen {
		return nil, parseErrorf(open.pos, "expected '(' after set operator")
	}

	values := make([]string, 0, 2)
	for {
		tok := parser.peek()
		if tok.kind == tokenRParen {
			parser.next()
			break
		}
		if tok.kind == tokenEOF {
			return nil, parseErrorf(tok.pos, "unterminated value set: missing ')'")
		}
		if tok.kind != tokenIdent {
			return nil, parseErrorf(tok.pos, "expected label value in set")
		}
		parser.next()
		if err := ValidateLabelValue(tok.text); err != nil {
			return nil, &ParseError{Position: tok.pos, Message: err.Error()}
		}
		values = append(values, tok.text)

		separator := parser.peek()
		if separator.kind == tokenComma {
			parser.next()
			if parser.peek().kind == tokenRParen {
				return nil, parseErrorf(parser.peek().pos, "trailing comma is not allowed in value set")
			}
			continue
		}
		if separator.kind != tokenRParen {
			return nil, parseErrorf(separator.pos, "expected ',' or ')' in value set")
		}
	}
	if len(values) == 0 {
		return nil, parseErrorf(open.pos, "value set must contain at least one value")
	}
	return values, nil
}

func detectContradictions(requirements []LabelRequirement) []Contradiction {
	groups := make(map[string][]int)
	for index, requirement := range requirements {
		key := requirement.Key.String()
		groups[key] = append(groups[key], index)
	}

	keys := make([]string, 0, len(groups))
	for key := range groups {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	contradictions := make([]Contradiction, 0)
	for _, key := range keys {
		if contradiction := analyzeKeyConstraints(key, requirements, groups[key]); contradiction != nil {
			contradictions = append(contradictions, *contradiction)
		}
	}
	return contradictions
}

func analyzeKeyConstraints(key string, requirements []LabelRequirement, indexes []int) *Contradiction {
	mustExist := false
	mustAbsent := false
	hasAllowed := false
	allowed := make(map[string]struct{})
	excluded := make(map[string]struct{})

	for _, index := range indexes {
		requirement := requirements[index]
		switch requirement.Operator {
		case LabelOpEqual, LabelOpDoubleEqual, LabelOpNotEqual, LabelOpIn, LabelOpExists:
			mustExist = true
		case LabelOpDoesNotExist:
			mustAbsent = true
		}

		switch requirement.Operator {
		case LabelOpEqual, LabelOpDoubleEqual:
			value := requirement.Values[0]
			if !hasAllowed {
				hasAllowed = true
				allowed[value] = struct{}{}
			} else {
				intersectStringSet(allowed, map[string]struct{}{value: {}})
			}
		case LabelOpIn:
			if !hasAllowed {
				hasAllowed = true
				for _, value := range requirement.Values {
					allowed[value] = struct{}{}
				}
			} else {
				candidate := make(map[string]struct{}, len(requirement.Values))
				for _, value := range requirement.Values {
					candidate[value] = struct{}{}
				}
				intersectStringSet(allowed, candidate)
			}
		case LabelOpNotEqual:
			excluded[requirement.Values[0]] = struct{}{}
		case LabelOpNotIn:
			for _, value := range requirement.Values {
				excluded[value] = struct{}{}
			}
		}
	}

	if mustExist && mustAbsent {
		return &Contradiction{Key: key, RequirementIndexes: append([]int(nil), indexes...), Reason: "requirements require the key to both exist and not exist"}
	}
	if mustAbsent {
		// A missing key satisfies DoesNotExist and every NotIn requirement.
		return nil
	}
	if hasAllowed {
		for value := range excluded {
			delete(allowed, value)
		}
		if len(allowed) == 0 {
			return &Contradiction{Key: key, RequirementIndexes: append([]int(nil), indexes...), Reason: "the intersection of positive value constraints is removed by negative constraints"}
		}
	}
	return nil
}

func containsString(values []string, wanted string) bool {
	for _, value := range values {
		if value == wanted {
			return true
		}
	}
	return false
}

func intersectStringSet(target map[string]struct{}, other map[string]struct{}) {
	for value := range target {
		if _, ok := other[value]; !ok {
			delete(target, value)
		}
	}
}
