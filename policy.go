package hpa

import (
	"fmt"
	"math"
	"time"
)

// ApplyScalingPolicies limits a recommendation with HPA v2 rate policies.
//
// Each policy allows a Pods delta or a Percent delta (rounded up) per
// periodSeconds. Changes already recorded in events within that policy's
// period are subtracted from its allowance. SelectMax chooses the policy that
// permits the largest replica change, SelectMin the smallest change, and
// SelectDisabled prevents scaling in the requested direction. Consequently,
// SelectMax picks the lower limit on scale-down and the higher limit on
// scale-up.
func ApplyScalingPolicies(
	currentReplicas int32,
	targetReplicas int32,
	policies []ScalingPolicy,
	selectPolicy SelectPolicy,
	events []ScaleEvent,
	now time.Time,
) (int32, error) {
	if currentReplicas < 0 || targetReplicas < 0 {
		return 0, fmt.Errorf("hpa: replica counts must not be negative")
	}

	if selectPolicy == "" {
		selectPolicy = SelectMax
	}
	switch selectPolicy {
	case SelectMax, SelectMin, SelectDisabled:
	default:
		return 0, fmt.Errorf("hpa: unsupported selectPolicy %q", selectPolicy)
	}
	if selectPolicy == SelectDisabled {
		return currentReplicas, nil
	}

	direction := directionOf(currentReplicas, targetReplicas)
	if direction == ScaleNone || len(policies) == 0 {
		return targetReplicas, nil
	}

	var selected int32
	first := true

	for _, policy := range policies {
		policyType, err := normalizePolicyType(policy.Type)
		if err != nil {
			return 0, err
		}
		if policy.Value <= 0 {
			return 0, fmt.Errorf("hpa: scaling policy value must be greater than zero")
		}
		if policy.PeriodSeconds <= 0 {
			return 0, fmt.Errorf("hpa: scaling policy periodSeconds must be greater than zero")
		}

		allowance := policyAllowance(currentReplicas, policyType, policy.Value)
		used := changesWithin(events, direction, policy.PeriodSeconds, now)
		available := allowance - used
		if available < 0 {
			available = 0
		}

		limit := currentReplicas
		if direction == ScaleUp {
			limit += available
			if limit < currentReplicas {
				limit = math.MaxInt32
			}
		} else {
			limit -= available
			if limit < 0 {
				limit = 0
			}
		}

		if first {
			selected = limit
			first = false
			continue
		}
		if direction == ScaleUp {
			switch selectPolicy {
			case SelectMax:
				if limit > selected {
					selected = limit
				}
			case SelectMin:
				if limit < selected {
					selected = limit
				}
			}
		} else {
			switch selectPolicy {
			case SelectMax:
				if limit < selected {
					selected = limit
				}
			case SelectMin:
				if limit > selected {
					selected = limit
				}
			}
		}
	}

	if first {
		return targetReplicas, nil
	}

	if direction == ScaleUp {
		if selected < currentReplicas {
			selected = currentReplicas
		}
		if targetReplicas < selected {
			return targetReplicas, nil
		}
		return selected, nil
	}

	if selected > currentReplicas {
		selected = currentReplicas
	}
	if targetReplicas > selected {
		return targetReplicas, nil
	}
	return selected, nil
}

// LimitReplicas is an alias for ApplyScalingPolicies.
func LimitReplicas(
	currentReplicas int32,
	targetReplicas int32,
	policies []ScalingPolicy,
	selectPolicy SelectPolicy,
	events []ScaleEvent,
	now time.Time,
) (int32, error) {
	return ApplyScalingPolicies(currentReplicas, targetReplicas, policies, selectPolicy, events, now)
}

func normalizePolicyType(policyType PolicyType) (PolicyType, error) {
	switch policyType {
	case PodsPolicy, "pods":
		return PodsPolicy, nil
	case PercentPolicy, "percent":
		return PercentPolicy, nil
	default:
		return "", fmt.Errorf("hpa: unsupported scaling policy type %q", policyType)
	}
}

func policyAllowance(currentReplicas int32, policyType PolicyType, value int32) int32 {
	switch policyType {
	case PodsPolicy:
		return value
	case PercentPolicy:
		delta := math.Ceil(float64(currentReplicas) * float64(value) / 100)
		if delta >= float64(math.MaxInt32) {
			return math.MaxInt32
		}
		return int32(delta)
	default:
		return 0
	}
}

func changesWithin(events []ScaleEvent, direction Direction, periodSeconds int32, now time.Time) int32 {
	period := time.Duration(periodSeconds) * time.Second
	periodStart := now.Add(-period)
	var total int32

	for _, event := range events {
		eventDirection := event.Direction
		if eventDirection == "" {
			eventDirection = directionOf(event.From, event.To)
		}
		if eventDirection != direction {
			continue
		}
		if !event.At.After(periodStart) || event.At.After(now) {
			continue
		}
		delta := event.Delta
		if delta < 0 {
			delta = -delta
		}
		if total > math.MaxInt32-delta {
			return math.MaxInt32
		}
		total += delta
	}

	return total
}
