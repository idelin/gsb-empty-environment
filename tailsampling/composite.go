package tailsampling

import (
	"fmt"
	"time"
)

// InvertPolicy wraps another policy and flips its four-state verdict.
// It is the mechanism that produces the top-priority InvertNotSampled veto.
type InvertPolicy struct {
	namedPolicy
	inner Policy
}

// NewInvertPolicy wraps inner; the wrapper name is used in diagnostics.
func NewInvertPolicy(name string, inner Policy) (*InvertPolicy, error) {
	if inner == nil {
		return nil, errNilPolicy
	}
	return &InvertPolicy{namedPolicy: namedPolicy{name: name}, inner: inner}, nil
}

// Evaluate returns the inverted verdict of the wrapped policy.
func (p *InvertPolicy) Evaluate(ctx EvalContext, trace *Trace) Decision {
	return p.inner.Evaluate(ctx, trace).Invert()
}

// AndPolicy requires every sub-policy to return Sampled. Any inverted or
// non-sampled verdict short-circuits the chain and is propagated verbatim,
// so an InvertNotSampled sub-verdict remains a hard veto inside an AND.
type AndPolicy struct {
	namedPolicy
	subPolicies []Policy
}

// NewAndPolicy builds an AND-combined policy.
func NewAndPolicy(name string, subPolicies ...Policy) (*AndPolicy, error) {
	if len(subPolicies) == 0 {
		return nil, errEmptySubPolicies
	}
	for _, policy := range subPolicies {
		if policy == nil {
			return nil, errNilPolicy
		}
	}
	return &AndPolicy{namedPolicy: namedPolicy{name: name}, subPolicies: subPolicies}, nil
}

// Evaluate returns Sampled only when every sub-policy returns Sampled.
func (p *AndPolicy) Evaluate(ctx EvalContext, trace *Trace) Decision {
	for _, policy := range p.subPolicies {
		decision := policy.Evaluate(ctx, trace)
		if decision != Sampled {
			return decision
		}
	}
	return Sampled
}

// CompositeSubPolicy binds a policy to its percentage of the global quota.
type CompositeSubPolicy struct {
	Policy         Policy
	RateAllocation float64 // percentage in [0,100] of max_total_spans_per_second
}

// CompositePolicy allocates a global span-rate budget among sub-policies.
//
// Sub-policies are evaluated in order. The first positive (retaining) match
// attempts to take a token from that sub-policy's dedicated bucket.
// InvertNotSampled matches are never retained: they fall through so another
// policy can still produce a verdict, while a veto remains available to the
// outer four-state combination.
type CompositePolicy struct {
	namedPolicy
	maxTotalSpansPerSecond float64
	subPolicies            []CompositeSubPolicy
	buckets                []*tokenBucket
	order                  []Policy
}

// NewCompositePolicy validates allocations and builds per-policy buckets.
func NewCompositePolicy(name string, maxTotalSpansPerSecond float64, subPolicies ...CompositeSubPolicy) (*CompositePolicy, error) {
	if maxTotalSpansPerSecond < 0 {
		return nil, fmt.Errorf("%w: total rate must be non-negative", errInvalidConfig)
	}
	if len(subPolicies) == 0 {
		return nil, errEmptySubPolicies
	}

	totalAllocation := 0.0
	buckets := make([]*tokenBucket, len(subPolicies))
	order := make([]Policy, len(subPolicies))
	for index, sub := range subPolicies {
		if sub.Policy == nil {
			return nil, errNilPolicy
		}
		if sub.RateAllocation < 0 || sub.RateAllocation > 100 {
			return nil, fmt.Errorf("%w: %s=%v", errInvalidAllocation, sub.Policy.Name(), sub.RateAllocation)
		}
		totalAllocation += sub.RateAllocation
		allocatedRate := maxTotalSpansPerSecond * sub.RateAllocation / 100
		buckets[index] = newTokenBucket(allocatedRate, time.Time{})
		order[index] = sub.Policy
	}
	if totalAllocation > 100.000001 {
		return nil, fmt.Errorf("%w: allocations sum to %.4f", errInvalidAllocation, totalAllocation)
	}

	return &CompositePolicy{
		namedPolicy:            namedPolicy{name: name},
		maxTotalSpansPerSecond: maxTotalSpansPerSecond,
		subPolicies:            subPolicies,
		buckets:                buckets,
		order:                  order,
	}, nil
}

// Evaluate applies ordered sub-policies and enforces per-policy quotas.
func (p *CompositePolicy) Evaluate(ctx EvalContext, trace *Trace) Decision {
	var firstNegative Decision
	for index, sub := range p.subPolicies {
		decision := sub.Policy.Evaluate(ctx, trace)
		if !decision.Sampled() {
			// Retain the strongest negative/inverted verdict as fallback.
			if firstNegative == NotSampled || decision.priority() > firstNegative.priority() {
				firstNegative = decision
			}
			continue
		}
		if p.buckets[index].tryTake(ctx.Now) {
			return decision
		}
		// Quota exhausted: this match is rate-limited; keep scanning so a
		// later sub-policy with available quota can still retain the trace.
	}
	if firstNegative == 0 {
		return NotSampled
	}
	return firstNegative
}
