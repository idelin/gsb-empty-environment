package flowspec

import "sync"

// Verdict is the final disposition computed for a packet.
type Verdict uint8

const (
	// VerdictPass means no rule or only non-terminal marking/limit actions hit.
	VerdictPass Verdict = iota
	// VerdictDiscard means a traffic-rate=0 action dropped the packet.
	VerdictDiscard
	// VerdictRateLimited means a positive rate limit was applied.
	VerdictRateLimited
	// VerdictRedirect means the packet is steered into a target VRF.
	VerdictRedirect
)

// CompiledRule pairs a validated rule with its parsed actions.
type CompiledRule struct {
	Rule   *Rule
	Action Action
}

// Decision is the accumulated result of running the ordered rule chain.
type Decision struct {
	Verdict Verdict
	// Matched lists the rule IDs that fired in §5.1 priority order.
	Matched []string

	RateLimit bool
	Rate      float32

	Redirect    bool
	RedirectVRF [6]byte

	MarkDSCP bool
	DSCP     uint8

	Sample bool

	// Conflicts aggregates conflict events raised by the fired rules.
	Conflicts []Conflict
}

// Engine is a compiled packet classifier. Rules are stored in RFC 8955 §5.1
// order and evaluated highest-priority first.
type Engine struct {
	mu      sync.RWMutex
	rules   []CompiledRule
	invalid []InvalidRule
}

// InvalidRule records a rule rejected during compilation and why.
type InvalidRule struct {
	Rule   *Rule
	Result ValidationResult
}

// Compile sorts and validates the supplied rules, producing an engine. Rules
// that fail RFC 8955 §6 are excluded from matching and reported separately so
// the control plane can log/withdraw them rather than silently enforcing.
func Compile(rules []*Rule, validator *Validator) *Engine {
	ordered := make([]*Rule, len(rules))
	copy(ordered, rules)
	SortRules(ordered)

	e := &Engine{}
	for _, rule := range ordered {
		var result ValidationResult
		if validator != nil {
			result = validator.Validate(rule)
		} else {
			result = ValidationResult{Valid: true, Reason: ReasonValid}
		}
		if !result.Valid {
			e.invalid = append(e.invalid, InvalidRule{Rule: rule, Result: result})
			continue
		}
		action, _ := ParseActions(rule.Communities)
		e.rules = append(e.rules, CompiledRule{Rule: rule, Action: action})
	}
	return e
}

// Classify runs the ordered rule chain over a packet. Non-terminal rules
// (Terminal bit clear) continue to lower-priority rules and their actions
// stack; a discard verdict or a rule with Terminal set stops the chain.
func (e *Engine) Classify(p Packet) Decision {
	e.mu.RLock()
	defer e.mu.RUnlock()

	var d Decision
	for _, cr := range e.rules {
		if !cr.Rule.Match(p) {
			continue
		}
		d.Matched = append(d.Matched, cr.Rule.ID)
		applyAction(&d, cr.Action)

		if cr.Action.Discard() {
			d.Verdict = VerdictDiscard
			return d
		}
		if cr.Action.Terminal {
			d.Verdict = finalizeVerdict(d)
			return d
		}
	}
	d.Verdict = finalizeVerdict(d)
	return d
}

// applyAction folds one rule's actions into the running decision.
func applyAction(d *Decision, a Action) {
	if a.RateLimit {
		if !d.RateLimit || a.RateBytesPerSec < d.Rate {
			d.Rate = a.RateBytesPerSec
		}
		d.RateLimit = true
	}
	if a.Redirect && !d.Redirect {
		d.Redirect = true
		d.RedirectVRF = a.RedirectVRF
	}
	if a.MarkDSCP {
		d.MarkDSCP = true
		d.DSCP = a.DSCP
	}
	if a.Sample {
		d.Sample = true
	}
	if len(a.Conflicts) > 0 {
		d.Conflicts = append(d.Conflicts, a.Conflicts...)
	}
}

func finalizeVerdict(d Decision) Verdict {
	switch {
	case d.Redirect:
		return VerdictRedirect
	case d.RateLimit && d.Rate > 0:
		return VerdictRateLimited
	default:
		return VerdictPass
	}
}

// Rules returns the compiled, validated rules in evaluation order.
func (e *Engine) Rules() []CompiledRule {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]CompiledRule, len(e.rules))
	copy(out, e.rules)
	return out
}

// Invalid returns the rules rejected by validation during compilation.
func (e *Engine) Invalid() []InvalidRule {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]InvalidRule, len(e.invalid))
	copy(out, e.invalid)
	return out
}
