package promql

import (
	"errors"
	"fmt"
	"math"
)

// BinaryOp identifies a PromQL binary operator.
type BinaryOp string

const (
	OpAdd   BinaryOp = "+"
	OpSub   BinaryOp = "-"
	OpMul   BinaryOp = "*"
	OpDiv   BinaryOp = "/"
	OpMod   BinaryOp = "%"
	OpPow   BinaryOp = "^"
	OpAtan2 BinaryOp = "atan2"

	OpEqual        BinaryOp = "=="
	OpNotEqual     BinaryOp = "!="
	OpGreater      BinaryOp = ">"
	OpLess         BinaryOp = "<"
	OpGreaterEqual BinaryOp = ">="
	OpLessEqual    BinaryOp = "<="

	OpAnd    BinaryOp = "and"
	OpOr     BinaryOp = "or"
	OpUnless BinaryOp = "unless"
)

// ErrManyToManyMatching is returned when vector matching has multiple samples
// on both sides of a match.
var ErrManyToManyMatching = errors.New("promql: many-to-many matching is not allowed")

// VectorMatching controls PromQL's on/ignoring and group_left/group_right
// modifiers. Nil slices mean "not specified"; a non-nil empty slice is an
// explicitly empty modifier, e.g. group_left().
type VectorMatching struct {
	On         []string
	Ignoring   []string
	GroupLeft  []string
	GroupRight []string
	Bool       bool
}

// VectorBinary evaluates an instant-vector binary operation.
//
// Arithmetic and comparison operators use one-to-one matching by default.
// group_left enables many-to-one matching and group_right one-to-many matching.
// Duplicate matches that are not made explicit are reported as
// ErrManyToManyMatching. Set operators (and/or/unless) permit many-to-many
// matching.
func VectorBinary(lhs, rhs Vector, op BinaryOp, matching VectorMatching) (Vector, error) {
	if err := validateMatching(matching); err != nil {
		return nil, err
	}
	if !isKnownBinaryOp(op) {
		return nil, fmt.Errorf("promql: unsupported binary operator %q", op)
	}

	if isSetOperator(op) {
		if matching.GroupLeft != nil || matching.GroupRight != nil {
			return nil, fmt.Errorf("promql: group modifiers are not allowed with %s", op)
		}
		if matching.Bool {
			return nil, fmt.Errorf("promql: bool modifier is not allowed with %s", op)
		}
		return vectorSetOperation(lhs, rhs, op, matching), nil
	}

	if matching.Bool && !isComparisonOperator(op) {
		return nil, fmt.Errorf("promql: bool modifier is only valid for comparison operators")
	}

	groupLeft := matching.GroupLeft != nil
	groupRight := matching.GroupRight != nil

	many, one := lhs, rhs
	if groupRight {
		many, one = rhs, lhs
	}

	oneBySignature := make(map[string]Sample, len(one))
	for _, sample := range one {
		if IsStaleNaN(sample.V) {
			continue
		}
		signature := matchingSignature(sample.Metric, matching)
		if _, exists := oneBySignature[signature]; exists {
			return nil, fmt.Errorf("%w: duplicate match on the one side for %s", ErrManyToManyMatching, signature)
		}
		oneBySignature[signature] = sample
	}

	out := make(Vector, 0, len(many))
	seenMany := make(map[string]struct{}, len(many))
	seenResult := make(map[string]struct{}, len(many))

	for _, manySample := range many {
		if IsStaleNaN(manySample.V) {
			continue
		}
		signature := matchingSignature(manySample.Metric, matching)
		oneSample, found := oneBySignature[signature]
		if !found {
			continue
		}

		if !groupLeft && !groupRight {
			if _, duplicate := seenMany[signature]; duplicate {
				return nil, fmt.Errorf("%w: multiple samples on the left side match %s", ErrManyToManyMatching, signature)
			}
			seenMany[signature] = struct{}{}
		}

		leftValue, rightValue := manySample.V, oneSample.V
		if groupRight {
			leftValue, rightValue = oneSample.V, manySample.V
		}

		compareResult, numericValue := applyBinary(op, leftValue, rightValue)
		sampleValue := numericValue
		if isComparisonOperator(op) {
			if matching.Bool {
				if compareResult {
					sampleValue = 1
				} else {
					sampleValue = 0
				}
			} else {
				if !compareResult {
					continue
				}
				// A filtering comparison propagates the left-hand value.
				sampleValue = leftValue
			}
		}

		resultMetric := binaryResultMetric(manySample.Metric, oneSample.Metric, op, matching)
		resultKey := resultMetric.Canonical()
		if _, duplicate := seenResult[resultKey]; duplicate {
			return nil, fmt.Errorf("%w: duplicate result label set %s", ErrManyToManyMatching, resultMetric)
		}
		seenResult[resultKey] = struct{}{}

		out = append(out, Sample{
			Metric: resultMetric,
			T:      manySample.T,
			V:      sampleValue,
		})
	}
	return sortedVector(out), nil
}

// Binary is a short alias for VectorBinary.
func Binary(lhs, rhs Vector, op BinaryOp, matching VectorMatching) (Vector, error) {
	return VectorBinary(lhs, rhs, op, matching)
}

func validateMatching(matching VectorMatching) error {
	if matching.On != nil && matching.Ignoring != nil {
		return fmt.Errorf("promql: on and ignoring are mutually exclusive")
	}
	if matching.GroupLeft != nil && matching.GroupRight != nil {
		return fmt.Errorf("promql: group_left and group_right are mutually exclusive")
	}
	return nil
}

func matchingSignature(labels Labels, matching VectorMatching) string {
	if matching.On != nil {
		projected := make(Labels, len(matching.On))
		for _, name := range matching.On {
			if value, ok := labels[name]; ok {
				projected[name] = value
			}
		}
		return projected.Canonical()
	}

	projected := cloneLabels(labels)
	delete(projected, MetricName)
	for _, name := range matching.Ignoring {
		delete(projected, name)
	}
	return projected.Canonical()
}

func binaryResultMetric(many, one Labels, op BinaryOp, matching VectorMatching) Labels {
	var result Labels
	switch {
	case matching.GroupLeft != nil || matching.GroupRight != nil:
		result = cloneLabels(many)
		if shouldDropMetricName(op, matching.Bool) {
			delete(result, MetricName)
		}
	case matching.On != nil:
		result = make(Labels, len(matching.On))
		for _, name := range matching.On {
			if value, ok := many[name]; ok {
				result[name] = value
			}
		}
	default:
		result = cloneLabels(many)
		for _, name := range matching.Ignoring {
			delete(result, name)
		}
		if shouldDropMetricName(op, matching.Bool) {
			delete(result, MetricName)
		}
	}

	for _, name := range matching.IncludeLabels() {
		value, ok := one[name]
		if !ok {
			delete(result, name)
			continue
		}
		result[name] = value
	}
	return result
}

// IncludeLabels returns the labels named by whichever group modifier is set.
func (m VectorMatching) IncludeLabels() []string {
	if m.GroupLeft != nil {
		return m.GroupLeft
	}
	if m.GroupRight != nil {
		return m.GroupRight
	}
	return nil
}

func shouldDropMetricName(op BinaryOp, boolModifier bool) bool {
	if isComparisonOperator(op) {
		return boolModifier
	}
	return !isSetOperator(op)
}

func vectorSetOperation(lhs, rhs Vector, op BinaryOp, matching VectorMatching) Vector {
	rightSignatures := make(map[string]struct{}, len(rhs))
	for _, sample := range rhs {
		if IsStaleNaN(sample.V) {
			continue
		}
		rightSignatures[matchingSignature(sample.Metric, matching)] = struct{}{}
	}

	var out Vector
	switch op {
	case OpAnd:
		for _, sample := range lhs {
			if IsStaleNaN(sample.V) {
				continue
			}
			if _, found := rightSignatures[matchingSignature(sample.Metric, matching)]; found {
				sample.Metric = cloneLabels(sample.Metric)
				out = append(out, sample)
			}
		}
	case OpUnless:
		for _, sample := range lhs {
			if IsStaleNaN(sample.V) {
				continue
			}
			if _, found := rightSignatures[matchingSignature(sample.Metric, matching)]; !found {
				sample.Metric = cloneLabels(sample.Metric)
				out = append(out, sample)
			}
		}
	case OpOr:
		leftSignatures := make(map[string]struct{}, len(lhs))
		for _, sample := range lhs {
			if IsStaleNaN(sample.V) {
				continue
			}
			leftSignatures[matchingSignature(sample.Metric, matching)] = struct{}{}
			sample.Metric = cloneLabels(sample.Metric)
			out = append(out, sample)
		}
		for _, sample := range rhs {
			if IsStaleNaN(sample.V) {
				continue
			}
			if _, found := leftSignatures[matchingSignature(sample.Metric, matching)]; found {
				continue
			}
			sample.Metric = cloneLabels(sample.Metric)
			out = append(out, sample)
		}
	}
	return sortedVector(out)
}

func applyBinary(op BinaryOp, left, right float64) (bool, float64) {
	switch op {
	case OpAdd:
		return false, left + right
	case OpSub:
		return false, left - right
	case OpMul:
		return false, left * right
	case OpDiv:
		return false, left / right
	case OpMod:
		return false, math.Mod(left, right)
	case OpPow:
		return false, math.Pow(left, right)
	case OpAtan2:
		return false, math.Atan2(left, right)
	case OpEqual:
		return left == right, 0
	case OpNotEqual:
		return left != right, 0
	case OpGreater:
		return left > right, 0
	case OpLess:
		return left < right, 0
	case OpGreaterEqual:
		return left >= right, 0
	case OpLessEqual:
		return left <= right, 0
	default:
		return false, math.NaN()
	}
}

func isKnownBinaryOp(op BinaryOp) bool {
	switch op {
	case OpAdd, OpSub, OpMul, OpDiv, OpMod, OpPow, OpAtan2,
		OpEqual, OpNotEqual, OpGreater, OpLess, OpGreaterEqual, OpLessEqual,
		OpAnd, OpOr, OpUnless:
		return true
	default:
		return false
	}
}

func isComparisonOperator(op BinaryOp) bool {
	switch op {
	case OpEqual, OpNotEqual, OpGreater, OpLess, OpGreaterEqual, OpLessEqual:
		return true
	default:
		return false
	}
}

func isSetOperator(op BinaryOp) bool {
	switch op {
	case OpAnd, OpOr, OpUnless:
		return true
	default:
		return false
	}
}
