// Package pdb implements an embeddable PodDisruptionBudget budget calculator
// and concurrent eviction adjudicator using only the Go standard library.
package pdb

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// IntOrString mirrors the upstream intstr.IntOrString: a value that is either
// a plain integer (e.g. 2) or a percentage string (e.g. "50%"). A bare numeric
// string such as "5" is interpreted as the integer 5.
type IntOrString struct {
	// Type is 0 for an integer value and 1 for a string value.
	Type   int
	IntVal int32
	StrVal string
}

const (
	intType    = 0
	stringType = 1
)

// FromInt builds an integer IntOrString.
func FromInt(val int) IntOrString {
	return IntOrString{Type: intType, IntVal: int32(val)}
}

// FromString builds a string IntOrString, typically a percentage such as "50%".
func FromString(val string) IntOrString {
	return IntOrString{Type: stringType, StrVal: val}
}

// IsPercent reports whether the value carries a percentage suffix.
func (v IntOrString) IsPercent() bool {
	return v.Type == stringType && strings.HasSuffix(strings.TrimSpace(v.StrVal), "%")
}

// numeric decomposes the value into either an integer or a percentage in the
// closed interval [0, 100].
func (v IntOrString) numeric() (intVal int, percent int, isPercent bool, err error) {
	if v.Type == intType {
		if v.IntVal < 0 {
			return 0, 0, false, fmt.Errorf("%w: negative integer %d", ErrInvalidSpec, v.IntVal)
		}
		return int(v.IntVal), 0, false, nil
	}

	raw := strings.TrimSpace(v.StrVal)
	if strings.HasSuffix(raw, "%") {
		pct, parseErr := strconv.Atoi(strings.TrimSpace(strings.TrimSuffix(raw, "%")))
		if parseErr != nil {
			return 0, 0, false, fmt.Errorf("%w: invalid percentage %q: %v", ErrInvalidSpec, v.StrVal, parseErr)
		}
		if pct < 0 || pct > 100 {
			return 0, 0, false, fmt.Errorf("%w: percentage must be within [0,100], got %d", ErrInvalidSpec, pct)
		}
		return 0, pct, true, nil
	}

	parsed, parseErr := strconv.Atoi(raw)
	if parseErr != nil {
		return 0, 0, false, fmt.Errorf("%w: invalid integer string %q: %v", ErrInvalidSpec, v.StrVal, parseErr)
	}
	if parsed < 0 {
		return 0, 0, false, fmt.Errorf("%w: negative integer %d", ErrInvalidSpec, parsed)
	}
	return parsed, 0, false, nil
}

// ceilPercentage computes ceil(pct/100 * total) with exact integer arithmetic,
// avoiding any floating-point rounding error. It is the rounding rule applied
// by the upstream disruption controller to both minAvailable percentages and
// maxUnavailable percentages.
func ceilPercentage(pct, total int) int {
	if total <= 0 || pct <= 0 {
		return 0
	}
	return (total*pct + 99) / 100
}

var errNegativeExpected = errors.New("expectedPods must not be negative")
