package hpa

import (
	"fmt"
	"math"
	"sort"
	"sync"
	"time"
)

// DefaultScaleUpRules returns Kubernetes' autoscaling/v2 default scale-up
// behavior: at most 4 pods or 100% every 15 seconds, whichever is larger.
func DefaultScaleUpRules() ScalingRules {
	return ScalingRules{
		Policies: []ScalingPolicy{
			{Type: PodsPolicy, Value: 4, PeriodSeconds: 15},
			{Type: PercentPolicy, Value: 100, PeriodSeconds: 15},
		},
		SelectPolicy: MaxPolicy,
	}
}

// DefaultScaleDownRules returns Kubernetes' autoscaling/v2 default scale-down
// behavior: at most 100% of the replicas every 15 seconds.
func DefaultScaleDownRules() ScalingRules {
	return ScalingRules{
		Policies: []ScalingPolicy{
			{Type: PercentPolicy, Value: 100, PeriodSeconds: 15},
		},
		SelectPolicy: MaxPolicy,
	}
}

// Validate checks policy fields. Empty Policies is valid and selects the
// direction's defaults when used by RateLimiter.
func (r ScalingRules) Validate() error {
	switch r.SelectPolicy {
	case "", MaxPolicy, MinPolicy, DisabledPolicy:
	default:
		return fmt.Errorf("hpa: invalid SelectPolicy %q", r.SelectPolicy)
	}
	for _, policy := range r.Policies {
		if policy.Type != PodsPolicy && policy.Type != PercentPolicy {
			return fmt.Errorf("hpa: invalid scaling policy type %q", policy.Type)
		}
		if policy.Value <= 0 {
			return fmt.Errorf("hpa: scaling policy value must be positive")
		}
		if policy.PeriodSeconds <= 0 || policy.PeriodSeconds > 1800 {
			return fmt.Errorf("hpa: scaling policy periodSeconds must be in [1, 1800]")
		}
	}
	return nil
}

// RateLimiter retains an exact timeline of applied scale changes.
type RateLimiter struct {
	mu     sync.Mutex
	events []ScaleEvent
}

// NewRateLimiter returns an empty event timeline.
func NewRateLimiter() *RateLimiter {
	return &RateLimiter{}
}

// RecordChange records an applied change. No-op changes are not recorded.
func (r *RateLimiter) RecordChange(at time.Time, from, to int32) {
	if r == nil || from == to {
		return
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.events = append(r.events, ScaleEvent{At: at, From: from, To: to})
	sort.SliceStable(r.events, func(i, j int) bool {
		return r.events[i].At.Before(r.events[j].At)
	})
}

// Events returns a copy of the retained timeline.
func (r *RateLimiter) Events() []ScaleEvent {
	if r == nil {
		return nil
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]ScaleEvent, len(r.events))
	copy(out, r.events)
	return out
}

// Prune discards events older than retention. It is useful when the caller
// knows the maximum policy period.
func (r *RateLimiter) Prune(now time.Time, retention time.Duration) {
	if r == nil || retention < 0 {
		return
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.pruneLocked(now, retention)
}

// Limit calculates the allowed absolute replica boundary for direction.
//
// Each policy starts with the replica count at the beginning of its period.
// Percent policies round that baseline's percentage up. Changes already made
// in the policy period are deducted in the same direction. The final boundary
// is selected with HPA's Max/Min/Disabled semantics.
func (r *RateLimiter) Limit(
	now time.Time,
	currentReplicas int32,
	direction ScaleDirection,
	rules ScalingRules,
) (RateLimitResult, error) {
	if currentReplicas < 0 {
		return RateLimitResult{}, fmt.Errorf("hpa: current replicas must be non-negative")
	}
	if err := rules.Validate(); err != nil {
		return RateLimitResult{}, err
	}

	result := RateLimitResult{
		Direction:       direction,
		CurrentReplicas: currentReplicas,
		AllowedLimit:    currentReplicas,
		SelectPolicy:    rules.SelectPolicy,
	}
	if direction == DirectionNone {
		return result, nil
	}
	if result.SelectPolicy == "" {
		result.SelectPolicy = MaxPolicy
	}
	if result.SelectPolicy == DisabledPolicy {
		result.Disabled = true
		return result, nil
	}

	policies := rules.Policies
	if len(policies) == 0 {
		if direction == DirectionUp {
			policies = DefaultScaleUpRules().Policies
		} else {
			policies = DefaultScaleDownRules().Policies
		}
	}

	r.mu.Lock()
	events := make([]ScaleEvent, len(r.events))
	copy(events, r.events)
	r.mu.Unlock()

	first := true
	for _, policy := range policies {
		detail := evaluatePolicy(now, currentReplicas, direction, policy, events)
		result.Policies = append(result.Policies, detail)

		if first {
			result.AllowedLimit = detail.AllowedLimit
			first = false
			continue
		}
		switch result.SelectPolicy {
		case MaxPolicy:
			if direction == DirectionUp {
				// More allowed growth is the larger boundary.
				if detail.AllowedLimit > result.AllowedLimit {
					result.AllowedLimit = detail.AllowedLimit
				}
			} else {
				// More allowed removal is the smaller boundary.
				if detail.AllowedLimit < result.AllowedLimit {
					result.AllowedLimit = detail.AllowedLimit
				}
			}
		case MinPolicy:
			if direction == DirectionUp {
				if detail.AllowedLimit < result.AllowedLimit {
					result.AllowedLimit = detail.AllowedLimit
				}
			} else {
				if detail.AllowedLimit > result.AllowedLimit {
					result.AllowedLimit = detail.AllowedLimit
				}
			}
		}
	}
	return result, nil
}

func evaluatePolicy(
	now time.Time,
	currentReplicas int32,
	direction ScaleDirection,
	policy ScalingPolicy,
	events []ScaleEvent,
) PolicyLimitDetail {
	windowStart := now.Add(-time.Duration(policy.PeriodSeconds) * time.Second)

	var netChange int64
	var consumed int64
	for _, event := range events {
		if event.At.Before(windowStart) || event.At.After(now) {
			continue
		}
		delta := int64(event.To) - int64(event.From)
		netChange += delta
		switch direction {
		case DirectionUp:
			if delta > 0 {
				consumed += delta
			}
		case DirectionDown:
			if delta < 0 {
				consumed -= delta
			}
		}
	}

	// current == base + netChange, so subtracting the in-window net change
	// reconstructs the replica count at the start of the policy window.
	base := int64(currentReplicas) - netChange
	if base < 0 {
		base = 0
	}

	var allowance int64
	switch policy.Type {
	case PodsPolicy:
		allowance = int64(policy.Value)
	case PercentPolicy:
		allowance = int64(math.Ceil(float64(base) * float64(policy.Value) / 100.0))
	}

	remaining := allowance - consumed
	if remaining < 0 {
		remaining = 0
	}

	limit := int64(currentReplicas)
	switch direction {
	case DirectionUp:
		limit += remaining
	case DirectionDown:
		limit -= remaining
		if limit < 0 {
			limit = 0
		}
	}
	if limit > math.MaxInt32 {
		limit = math.MaxInt32
	}

	return PolicyLimitDetail{
		Policy:       policy,
		BaseReplicas: int32(base),
		Allowance:    clampInt64ToInt32(allowance),
		Consumed:     clampInt64ToInt32(consumed),
		Remaining:    clampInt64ToInt32(remaining),
		AllowedLimit: int32(limit),
	}
}

func (r *RateLimiter) pruneLocked(now time.Time, retention time.Duration) {
	cutoff := now.Add(-retention)
	kept := r.events[:0]
	for _, event := range r.events {
		if event.At.After(now) || event.At.Before(cutoff) {
			continue
		}
		kept = append(kept, event)
	}
	r.events = kept
}

func clampInt64ToInt32(value int64) int32 {
	switch {
	case value <= 0:
		return 0
	case value > math.MaxInt32:
		return math.MaxInt32
	default:
		return int32(value)
	}
}
