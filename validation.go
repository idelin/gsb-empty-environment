package flowspec

import (
	"fmt"
	"net/netip"
	"sync"
)

// InvalidReason categorises why RFC 8955 §6 rejected a rule.
type InvalidReason uint8

const (
	// ReasonValid indicates a rule that passes every §6 check.
	ReasonValid InvalidReason = iota
	// ReasonNoDstPrefix means the rule lacks the mandatory type-1 component.
	ReasonNoDstPrefix
	// ReasonNoRoute means no unicast route covers the destination prefix.
	ReasonNoRoute
	// ReasonCoveringAS means the best covering route's origin AS differs.
	ReasonCoveringAS
	// ReasonMoreSpecificAS means a more-specific sub-prefix has a best route
	// originated by a different AS than the Flow Spec originator.
	ReasonMoreSpecificAS
)

// String renders a stable diagnostic name for the reason.
func (r InvalidReason) String() string {
	switch r {
	case ReasonValid:
		return "valid"
	case ReasonNoDstPrefix:
		return "no-destination-prefix"
	case ReasonNoRoute:
		return "no-covering-route"
	case ReasonCoveringAS:
		return "covering-route-as-mismatch"
	case ReasonMoreSpecificAS:
		return "more-specific-as-mismatch"
	default:
		return "unknown"
	}
}

// ValidationResult records the outcome of the §6 procedure.
type ValidationResult struct {
	Valid  bool
	Reason InvalidReason
	// Conflicting is the offending more-specific or covering route, populated
	// for AS mismatch diagnostics.
	Conflicting *UniRoute
}

// Validator runs the RFC 8955 §6 validation procedure against a shared RIB and
// caches per-rule outcomes so RIB churn can be handled incrementally.
type Validator struct {
	rib *RIB

	mu       sync.Mutex
	cache    map[string]*cachedValidation
	ribAtGen uint64
}

type cachedValidation struct {
	rule   *Rule
	result ValidationResult
	ribGen uint64
}

// cacheKey returns the memoisation key for a rule. An explicit ID is preferred
// for stable cross-update identity; anonymous rules fall back to their pointer
// so they can never collide with each other.
func cacheKey(rule *Rule) string {
	if rule.ID != "" {
		return rule.ID
	}
	return "ptr:" + fmt.Sprintf("%p", rule)
}

// NewValidator binds a validator to an existing unicast RIB.
func NewValidator(rib *RIB) *Validator {
	return &Validator{rib: rib, cache: make(map[string]*cachedValidation)}
}

// Validate applies RFC 8955 §6 to a single rule. It is a pure function of the
// rule and the current RIB state.
func (v *Validator) Validate(rule *Rule) ValidationResult {
	dst, ok := rule.DstPrefix()
	if !ok {
		return ValidationResult{Valid: false, Reason: ReasonNoDstPrefix}
	}

	// (1) The best route for the destination prefix itself. A longest-prefix
	// lookup yields the best path whose prefix covers the Flow Spec prefix;
	// when the exact prefix exists LPM returns it.
	covering, found := v.rib.LPM(dst.Addr())
	if !found || !covering.Prefix.Contains(dst.Addr()) {
		return ValidationResult{Valid: false, Reason: ReasonNoRoute}
	}
	if covering.OriginAS != rule.OriginAS {
		return ValidationResult{
			Valid:       false,
			Reason:      ReasonCoveringAS,
			Conflicting: &covering,
		}
	}

	// (2) Every more-specific sub-prefix best route must share the origin AS.
	// This blocks a neighbour from injecting an all-traffic discard rule for a
	// prefix it does not control even when a covering aggregate matches.
	for _, more := range v.rib.MoreSpecific(dst) {
		if more.OriginAS != rule.OriginAS {
			conflict := more
			return ValidationResult{
				Valid:       false,
				Reason:      ReasonMoreSpecificAS,
				Conflicting: &conflict,
			}
		}
	}
	return ValidationResult{Valid: true, Reason: ReasonValid}
}

// Check validates a rule and memoises the result keyed by rule.ID. Repeated
// checks against an unchanged RIB return the cached outcome.
func (v *Validator) Check(rule *Rule) ValidationResult {
	gen := v.rib.Version()
	v.mu.Lock()
	defer v.mu.Unlock()
	key := cacheKey(rule)
	if entry, ok := v.cache[key]; ok && entry.ribGen == gen {
		return entry.result
	}
	result := v.Validate(rule)
	v.cache[key] = &cachedValidation{rule: rule, result: result, ribGen: gen}
	v.ribAtGen = gen
	return result
}

// Revalidate re-runs validation for a single rule after a RIB change and
// refreshes its cache. It returns the fresh outcome.
func (v *Validator) Revalidate(rule *Rule) ValidationResult {
	result := v.Validate(rule)
	v.mu.Lock()
	v.cache[cacheKey(rule)] = &cachedValidation{
		rule:   rule,
		result: result,
		ribGen: v.rib.Version(),
	}
	v.mu.Unlock()
	return result
}

// RevalidateAll revalidates every cached rule and returns the subset whose
// validity flipped relative to the previous cached outcome. Use it after a
// batch of RIB updates to obtain the affected rules incrementally.
func (v *Validator) RevalidateAll() []Transition {
	gen := v.rib.Version()
	v.mu.Lock()
	defer v.mu.Unlock()

	var transitions []Transition
	for _, entry := range v.cache {
		fresh := v.Validate(entry.rule)
		if !equalResult(entry.result, fresh) {
			transitions = append(transitions, Transition{
				RuleID: entry.rule.ID,
				Before: entry.result,
				After:  fresh,
			})
		}
		entry.result = fresh
		entry.ribGen = gen
	}
	v.ribAtGen = gen
	return transitions
}

// AffectedBy returns the cached rule identifiers whose destination prefix is
// covered by or equal to changed, allowing a RIB update to trigger targeted
// Revalidate calls instead of a full sweep.
func (v *Validator) AffectedBy(changed netip.Prefix) []string {
	v.mu.Lock()
	defer v.mu.Unlock()
	var ids []string
	for _, entry := range v.cache {
		dst, ok := entry.rule.DstPrefix()
		if !ok {
			continue
		}
		if prefixesIntersect(dst, changed) {
			ids = append(ids, entry.rule.ID)
		}
	}
	return ids
}

// Transition describes a rule whose validation outcome changed.
type Transition struct {
	RuleID string
	Before ValidationResult
	After  ValidationResult
}

func equalResult(a, b ValidationResult) bool {
	return a.Valid == b.Valid && a.Reason == b.Reason
}

// prefixesIntersect reports whether either prefix contains the other. Either
// relationship means a route change at one can change validation of the other.
func prefixesIntersect(a, b netip.Prefix) bool {
	return a.Contains(b.Addr()) || b.Contains(a.Addr())
}
