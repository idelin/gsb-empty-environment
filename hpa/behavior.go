package hpa

import (
	"fmt"
	"math"
	"time"
)

// Recommendation is one entry of a stabilization history.
type Recommendation struct {
	Time     time.Time
	Replicas int32
}

// PolicyType is the unit used by a ScalingPolicy.
type PolicyType string

const (
	// PodsPolicy limits the change in absolute pod count.
	PodsPolicy PolicyType = "Pods"

	// PercentPolicy limits the change as a percentage of the replica count at
	// the start of the policy period.
	PercentPolicy PolicyType = "Percent"
)

// SelectPolicy chooses between multiple scaling policies.
type SelectPolicy string

const (
	// SelectMax selects the policy that permits the largest change.
	SelectMax SelectPolicy = "Max"

	// SelectMin selects the policy that permits the smallest change.
	SelectMin SelectPolicy = "Min"

	// SelectDisabled disables scaling in the relevant direction.
	SelectDisabled SelectPolicy = "Disabled"
)

// ScalingPolicy is one rolling-window rate limit.
type ScalingPolicy struct {
	Type          PolicyType
	Value         int32
	PeriodSeconds int32
}

// ScalingRules is the behaviour for one direction.
type ScalingRules struct {
	StabilizationWindowSeconds int32
	SelectPolicy               SelectPolicy
	Policies                   []ScalingPolicy
}

// Behavior groups the scale-up and scale-down rules.
type Behavior struct {
	ScaleUp   ScalingRules
	ScaleDown ScalingRules
}

func (b Behavior) clone() Behavior {
	b.ScaleUp.Policies = append([]ScalingPolicy(nil), b.ScaleUp.Policies...)
	b.ScaleDown.Policies = append([]ScalingPolicy(nil), b.ScaleDown.Policies...)
	return b
}

// DefaultBehavior returns the Kubernetes defaults: scale-up is unrestricted by
// a stabilization window and permits 4 pods or 100% per 15s (whichever is
// larger); scale-down stabilizes for 300s and permits 100% per 15s.
func DefaultBehavior() Behavior {
	return Behavior{
		ScaleUp: ScalingRules{
			SelectPolicy: SelectMax,
			Policies: []ScalingPolicy{
				{Type: PodsPolicy, Value: 4, PeriodSeconds: 15},
				{Type: PercentPolicy, Value: 100, PeriodSeconds: 15},
			},
		},
		ScaleDown: ScalingRules{
			StabilizationWindowSeconds: 300,
			SelectPolicy:               SelectMax,
			Policies: []ScalingPolicy{
				{Type: PercentPolicy, Value: 100, PeriodSeconds: 15},
			},
		},
	}
}

func (b *Behavior) normalize() error {
	if err := b.ScaleUp.normalize(); err != nil {
		return err
	}
	return b.ScaleDown.normalize()
}

func (r *ScalingRules) normalize() error {
	if r.StabilizationWindowSeconds < 0 {
		return fmt.Errorf("%w: stabilizationWindowSeconds must be >= 0", ErrInvalidConfig)
	}
	if r.SelectPolicy == "" {
		r.SelectPolicy = SelectMax
	}
	switch r.SelectPolicy {
	case SelectMax, SelectMin, SelectDisabled:
	default:
		return fmt.Errorf("%w: unknown selectPolicy %q", ErrInvalidConfig, r.SelectPolicy)
	}
	for i := range r.Policies {
		p := &r.Policies[i]
		switch p.Type {
		case PodsPolicy, PercentPolicy:
		default:
			return fmt.Errorf("%w: unknown policy type %q", ErrInvalidConfig, p.Type)
		}
		if p.Value < 0 {
			return fmt.Errorf("%w: policy value must be >= 0", ErrInvalidConfig)
		}
		if p.PeriodSeconds <= 0 {
			return fmt.Errorf("%w: policy periodSeconds must be > 0", ErrInvalidConfig)
		}
	}
	return nil
}

// ScaleLimit is the result of applying one direction's policies.
type ScaleLimit struct {
	// Replicas is the maximum (scale-up) or minimum (scale-down) replica count
	// allowed by the policies.
	Replicas int32

	// HasLimit is false when the direction has no policies, in which case
	// Replicas is meaningless.
	HasLimit bool

	// Enabled is false when selectPolicy is Disabled.
	Enabled bool
}

// ScaleUpLimit applies the scale-up policies to the event ledger.
func ScaleUpLimit(currentReplicas int32, events []ScaleEvent, rules ScalingRules, now time.Time) ScaleLimit {
	if rules.SelectPolicy == SelectDisabled {
		return ScaleLimit{Replicas: currentReplicas, Enabled: false}
	}
	if len(rules.Policies) == 0 {
		return ScaleLimit{Replicas: math.MaxInt32, Enabled: true}
	}

	selectMax := rules.SelectPolicy != SelectMin
	limit := ScaleLimit{Enabled: true, HasLimit: true}
	for i, policy := range rules.Policies {
		added := replicasChangedInPeriod(events, now, policy.PeriodSeconds, true)
		periodStart := currentReplicas - added
		if periodStart < 0 {
			periodStart = 0
		}
		proposed := scaleUpProposal(periodStart, policy)
		if i == 0 {
			limit.Replicas = proposed
			continue
		}
		if selectMax {
			if proposed > limit.Replicas {
				limit.Replicas = proposed
			}
		} else if proposed < limit.Replicas {
			limit.Replicas = proposed
		}
	}
	// The quota may already be exhausted; never let the limit suggest a
	// scale-down through the scale-up path.
	if limit.Replicas < currentReplicas {
		limit.Replicas = currentReplicas
	}
	return limit
}

// ScaleDownLimit applies the scale-down policies to the event ledger.
func ScaleDownLimit(currentReplicas int32, events []ScaleEvent, rules ScalingRules, now time.Time) ScaleLimit {
	if rules.SelectPolicy == SelectDisabled {
		return ScaleLimit{Replicas: currentReplicas, Enabled: false}
	}
	if len(rules.Policies) == 0 {
		return ScaleLimit{Replicas: 0, Enabled: true}
	}

	// For scale-down, "Max" means the largest change, i.e. the smallest
	// proposed replica count.
	selectMaxChange := rules.SelectPolicy != SelectMin
	limit := ScaleLimit{Enabled: true, HasLimit: true}
	for i, policy := range rules.Policies {
		deleted := replicasChangedInPeriod(events, now, policy.PeriodSeconds, false)
		periodStart := currentReplicas + deleted
		proposed := scaleDownProposal(periodStart, policy)
		if i == 0 {
			limit.Replicas = proposed
			continue
		}
		if selectMaxChange {
			if proposed < limit.Replicas {
				limit.Replicas = proposed
			}
		} else if proposed > limit.Replicas {
			limit.Replicas = proposed
		}
	}
	// The quota may already be exhausted; never let the limit suggest a
	// scale-up through the scale-down path.
	if limit.Replicas > currentReplicas {
		limit.Replicas = currentReplicas
	}
	if limit.Replicas < 0 {
		limit.Replicas = 0
	}
	return limit
}

func scaleUpProposal(periodStart int32, policy ScalingPolicy) int32 {
	switch policy.Type {
	case PodsPolicy:
		return addSaturated(periodStart, policy.Value)
	case PercentPolicy:
		proposed := ceilToInt32(float64(periodStart) * (1 + float64(policy.Value)/100))
		// Percent-based scaling from zero would otherwise be stuck forever.
		if proposed < 1 && policy.Value > 0 {
			proposed = 1
		}
		return proposed
	default:
		return periodStart
	}
}

func scaleDownProposal(periodStart int32, policy ScalingPolicy) int32 {
	switch policy.Type {
	case PodsPolicy:
		proposed := periodStart - policy.Value
		if proposed < 0 {
			proposed = 0
		}
		return proposed
	case PercentPolicy:
		proposed := floorToInt32(float64(periodStart) * (1 - float64(policy.Value)/100))
		if proposed < 0 {
			proposed = 0
		}
		return proposed
	default:
		return periodStart
	}
}

func addSaturated(a, b int32) int32 {
	if b <= 0 {
		return a
	}
	if a > math.MaxInt32-b {
		return math.MaxInt32
	}
	return a + b
}

// replicasChangedInPeriod sums the absolute replica change in one direction
// over [now-periodSeconds, now]. Events older than the window and events in the
// opposite direction are ignored.
func replicasChangedInPeriod(events []ScaleEvent, now time.Time, periodSeconds int32, up bool) int32 {
	if periodSeconds <= 0 {
		return 0
	}
	cutoff := now.Add(-time.Duration(periodSeconds) * time.Second)
	var sum int64
	for _, event := range events {
		if event.Time.Before(cutoff) || event.Time.After(now) {
			continue
		}
		delta := int64(event.ToReplicas) - int64(event.FromReplicas)
		if up {
			if delta > 0 {
				sum += delta
			}
		} else if delta < 0 {
			sum -= delta
		}
	}
	if sum > math.MaxInt32 {
		return math.MaxInt32
	}
	return int32(sum)
}

// ReplicasAddedInPeriod is exposed for observability and testing. It returns
// the number of pods added inside the policy period.
func ReplicasAddedInPeriod(events []ScaleEvent, now time.Time, periodSeconds int32) int32 {
	return replicasChangedInPeriod(events, now, periodSeconds, true)
}

// ReplicasDeletedInPeriod returns the number of pods removed inside the policy
// period.
func ReplicasDeletedInPeriod(events []ScaleEvent, now time.Time, periodSeconds int32) int32 {
	return replicasChangedInPeriod(events, now, periodSeconds, false)
}
