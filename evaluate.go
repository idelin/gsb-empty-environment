package taint

import (
	"math"
	"time"
)

// DefaultPreferNoSchedulePenalty is the score deducted per untolerated
// PreferNoSchedule taint.
const DefaultPreferNoSchedulePenalty = 100

// NoScheduleResult is the hard scheduling decision.
type NoScheduleResult struct {
	Allowed    bool    `json:"allowed"`
	Violations []Taint `json:"violations,omitempty"`
}

// PreferNoScheduleResult is the soft scheduling decision.
type PreferNoScheduleResult struct {
	Violations []Taint `json:"violations,omitempty"`
	Penalty    int     `json:"penalty"`
}

// NoExecuteAction describes the current eviction outcome.
type NoExecuteAction int

const (
	// NoExecuteNone means there is no active NoExecute deadline.
	NoExecuteNone NoExecuteAction = iota
	// NoExecuteEvictNow means the Pod must be evicted immediately.
	NoExecuteEvictNow
	// NoExecuteSchedule means the Pod should be evicted at the returned deadline.
	NoExecuteSchedule
)

func (action NoExecuteAction) String() string {
	switch action {
	case NoExecuteEvictNow:
		return "evict-now"
	case NoExecuteSchedule:
		return "schedule"
	case NoExecuteNone:
		return "none"
	default:
		return "unknown"
	}
}

// EvictionReason explains why immediate eviction is required.
type EvictionReason string

const (
	// ReasonUntoleratedNoExecute means at least one NoExecute taint has no
	// matching toleration.
	ReasonUntoleratedNoExecute EvictionReason = "untolerated-noexecute"
	// ReasonGracePeriodElapsed means every active NoExecute taint is tolerated,
	// but a finite toleration grace period has expired.
	ReasonGracePeriodElapsed EvictionReason = "toleration-seconds-elapsed"
)

// NoExecuteResult contains the evaluated eviction state.
type NoExecuteResult struct {
	Action         NoExecuteAction `json:"action"`
	Reason         EvictionReason  `json:"reason,omitempty"`
	Violations     []Taint         `json:"violations,omitempty"`
	ExpiringTaints []Taint         `json:"expiringTaints,omitempty"`
	Deadline       time.Time       `json:"deadline,omitempty"`
	Remaining      time.Duration   `json:"remaining,omitempty"`
	HasDeadline    bool            `json:"hasDeadline"`
}

// Decision combines the three independent taint effects.
type Decision struct {
	Admitted         bool                   `json:"admitted"`
	NoSchedule       NoScheduleResult       `json:"noSchedule"`
	PreferNoSchedule PreferNoScheduleResult `json:"preferNoSchedule"`
	NoExecute        NoExecuteResult        `json:"noExecute"`
}

// Evaluate computes all scheduling and eviction decisions for a Pod snapshot.
// Now is used as the implicit TimeAdded for NoExecute taints that do not
// provide one.
func Evaluate(tolerations []Toleration, taints []Taint, now time.Time) Decision {
	noSchedule := EvaluateNoSchedule(tolerations, taints)
	return Decision{
		Admitted:         noSchedule.Allowed,
		NoSchedule:       noSchedule,
		PreferNoSchedule: EvaluatePreferNoSchedule(tolerations, taints),
		NoExecute:        EvaluateNoExecute(tolerations, taints, now),
	}
}

// EvaluateNoSchedule applies the hard NoSchedule filter.
func EvaluateNoSchedule(tolerations []Toleration, taints []Taint) NoScheduleResult {
	violations := untoleratedForEffect(tolerations, taints, EffectNoSchedule)
	return NoScheduleResult{
		Allowed:    len(violations) == 0,
		Violations: violations,
	}
}

// EvaluatePreferNoSchedule applies the default soft penalty.
func EvaluatePreferNoSchedule(tolerations []Toleration, taints []Taint) PreferNoScheduleResult {
	return EvaluatePreferNoScheduleWithPenalty(tolerations, taints, DefaultPreferNoSchedulePenalty)
}

// EvaluatePreferNoScheduleWithPenalty applies a caller-provided penalty per
// untolerated PreferNoSchedule taint.
func EvaluatePreferNoScheduleWithPenalty(tolerations []Toleration, taints []Taint, penaltyPerTaint int) PreferNoScheduleResult {
	violations := untoleratedForEffect(tolerations, taints, EffectPreferNoSchedule)
	return PreferNoScheduleResult{
		Violations: violations,
		Penalty:    len(violations) * penaltyPerTaint,
	}
}

func untoleratedForEffect(tolerations []Toleration, taints []Taint, effect Effect) []Taint {
	var violations []Taint
	for _, taint := range taints {
		if taint.Effect != effect {
			continue
		}
		if !HasToleration(tolerations, taint) {
			violations = append(violations, cloneTaint(taint))
		}
	}
	return violations
}

// EvaluateNoExecute evaluates NoExecute taints as a state machine. An
// untolerated taint always wins and requires immediate eviction. Otherwise,
// finite grace periods are measured from TimeAdded, and the earliest deadline
// is returned. If a taint has both finite and unlimited matching tolerations,
// the unlimited toleration wins.
func EvaluateNoExecute(tolerations []Toleration, taints []Taint, now time.Time) NoExecuteResult {
	var noExecuteTaints []Taint
	for _, taint := range taints {
		if taint.Effect == EffectNoExecute {
			noExecuteTaints = append(noExecuteTaints, taint)
		}
	}
	if len(noExecuteTaints) == 0 {
		return NoExecuteResult{Action: NoExecuteNone}
	}

	var violations []Taint
	var expiring []Taint
	var earliest time.Time

	for _, taint := range noExecuteTaints {
		matched := false
		unlimited := false
		var minimumSeconds int64
		hasFinite := false

		for _, toleration := range tolerations {
			if !toleration.Tolerates(taint) {
				continue
			}
			matched = true
			if toleration.TolerationSeconds == nil {
				unlimited = true
				break
			}
			seconds := *toleration.TolerationSeconds
			if !hasFinite || seconds < minimumSeconds {
				minimumSeconds = seconds
				hasFinite = true
			}
		}

		if !matched {
			violations = append(violations, cloneTaint(taint))
			continue
		}
		if unlimited || !hasFinite {
			continue
		}

		deadline := taintDeadline(taint, minimumSeconds, now)
		if earliest.IsZero() || deadline.Before(earliest) {
			earliest = deadline
		}
		expiring = append(expiring, cloneTaint(taint))
	}

	if len(violations) > 0 {
		return NoExecuteResult{
			Action:     NoExecuteEvictNow,
			Reason:     ReasonUntoleratedNoExecute,
			Violations: violations,
		}
	}
	if earliest.IsZero() {
		return NoExecuteResult{Action: NoExecuteNone}
	}
	if !now.Before(earliest) {
		return NoExecuteResult{
			Action:         NoExecuteEvictNow,
			Reason:         ReasonGracePeriodElapsed,
			ExpiringTaints: expiring,
			Deadline:       earliest,
			HasDeadline:    true,
		}
	}
	return NoExecuteResult{
		Action:         NoExecuteSchedule,
		ExpiringTaints: expiring,
		Deadline:       earliest,
		Remaining:      earliest.Sub(now),
		HasDeadline:    true,
	}
}

func taintDeadline(taint Taint, seconds int64, now time.Time) time.Time {
	if seconds <= 0 {
		return now
	}

	start := now
	if taint.TimeAdded != nil {
		start = *taint.TimeAdded
	}

	const maxDurationSeconds = int64(math.MaxInt64 / int64(time.Second))
	if seconds > maxDurationSeconds {
		seconds = maxDurationSeconds
	}
	return start.Add(time.Duration(seconds) * time.Second)
}
