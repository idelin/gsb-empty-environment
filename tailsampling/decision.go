package tailsampling

import "errors"

var (
	errInvalidTraceID    = errors.New("tailsampling: trace id must be 16 bytes")
	errInvalidConfig     = errors.New("tailsampling: invalid processor configuration")
	errEmptyPolicies     = errors.New("tailsampling: at least one policy is required")
	errEmptySubPolicies  = errors.New("tailsampling: composite policy requires sub-policies")
	errInvalidAllocation = errors.New("tailsampling: rate_allocation must be within [0,100]")
	errNilPolicy         = errors.New("tailsampling: nil policy is not allowed")
	errRegexCompile      = errors.New("tailsampling: cannot compile string_attribute regex")
)

// Decision is the four-state tail sampling verdict.
//
// The states intentionally do not use their numeric order as precedence.
// Tail sampling combines policy verdicts with the strict priority:
//
//	InvertNotSampled > Sampled > InvertSampled > NotSampled
type Decision int

const (
	// NotSampled is the default "do not retain" verdict.
	NotSampled Decision = iota
	// Sampled means a policy positively matched and wants the trace retained.
	Sampled
	// InvertNotSampled is the veto state produced by inverting a Sampled match.
	InvertNotSampled
	// InvertSampled is the retain state produced by inverting a NotSampled verdict.
	InvertSampled
)

// priority implements the required, non-numeric four-state ordering.
func (d Decision) priority() int {
	switch d {
	case InvertNotSampled:
		return 4
	case Sampled:
		return 3
	case InvertSampled:
		return 2
	default:
		return 1
	}
}

// Sampled reports whether the final decision routes the trace to retention.
func (d Decision) Sampled() bool {
	return d == Sampled || d == InvertSampled
}

// Invert flips a decision through the invert-policy semantics.
//
//	Sampled        -> InvertNotSampled (hard veto)
//	NotSampled     -> InvertSampled
//	InvertNotSampled -> Sampled
//	InvertSampled  -> NotSampled
func (d Decision) Invert() Decision {
	switch d {
	case Sampled:
		return InvertNotSampled
	case NotSampled:
		return InvertSampled
	case InvertNotSampled:
		return Sampled
	default:
		return NotSampled
	}
}

// String renders the OTel-style decision name.
func (d Decision) String() string {
	switch d {
	case Sampled:
		return "Sampled"
	case InvertNotSampled:
		return "InvertNotSampled"
	case InvertSampled:
		return "InvertSampled"
	default:
		return "NotSampled"
	}
}

// combine selects the highest-priority verdict. The relative order of equal
// verdicts does not matter because they describe the same final action.
func combine(decisions ...Decision) Decision {
	result := NotSampled
	for _, decision := range decisions {
		if decision.priority() > result.priority() {
			result = decision
		}
	}
	return result
}
