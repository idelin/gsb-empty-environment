// Package circuitbreaker implements a Sentinel-inspired three-state circuit
// breaker (Closed -> Open -> HalfOpen) on top of the leaparray sliding
// window. Three trip strategies are supported: slow-call ratio with a minimum
// request gate, error ratio, and consecutive error count. Sleep timing and
// half-open probing are precise because time is read through an injectable
// clock.
package circuitbreaker

import (
	"errors"
	"fmt"
)

// Strategy selects the rule used to trip the breaker while Closed.
type Strategy int

const (
	// StrategySlowRequestRatio trips when the slow-call ratio of completed
	// requests in the window exceeds Rule.Threshold, provided at least
	// Rule.MinRequestAmount calls completed.
	StrategySlowRequestRatio Strategy = iota
	// StrategyErrorRatio trips when the error ratio of completed requests in
	// the window exceeds Rule.Threshold, provided at least
	// Rule.MinRequestAmount calls completed.
	StrategyErrorRatio
	// StrategyErrorCount trips when Rule.Threshold consecutive calls fail.
	StrategyErrorCount
)

// String names the strategy for diagnostics.
func (s Strategy) String() string {
	switch s {
	case StrategySlowRequestRatio:
		return "SlowRequestRatio"
	case StrategyErrorRatio:
		return "ErrorRatio"
	case StrategyErrorCount:
		return "ErrorCount"
	default:
		return fmt.Sprintf("Strategy(%d)", int(s))
	}
}

// State is one of the three breaker states.
type State int32

const (
	// StateClosed passes traffic and collects statistics.
	StateClosed State = iota
	// StateOpen rejects all traffic until the sleep timeout elapses.
	StateOpen
	// StateHalfOpen admits a bounded number of probes to test recovery.
	StateHalfOpen
)

// String names the state for diagnostics.
func (s State) String() string {
	switch s {
	case StateClosed:
		return "Closed"
	case StateOpen:
		return "Open"
	case StateHalfOpen:
		return "HalfOpen"
	default:
		return fmt.Sprintf("State(%d)", int(s))
	}
}

var (
	// ErrInvalidRule is returned when a Rule fails validation.
	ErrInvalidRule = errors.New("circuitbreaker: invalid rule")
	// ErrOpen is returned by Allow while the breaker is Open or when a
	// half-open probe quota is exhausted.
	ErrOpen = errors.New("circuitbreaker: breaker is open")
)

// Rule configures a breaker.
type Rule struct {
	// Strategy selects the trip strategy.
	Strategy Strategy
	// Threshold is a ratio in [0,1) for the ratio strategies, or the
	// consecutive-error count (>=1) for StrategyErrorCount.
	Threshold float64
	// RetryTimeoutMs is the Open-state sleep duration before the first
	// half-open probe is admitted.
	RetryTimeoutMs int64
	// MinRequestAmount gates the ratio strategies: a trip is evaluated only
	// after at least this many calls completed inside the window.
	MinRequestAmount int64
	// StatIntervalMs is the total sliding-window length. It is split into
	// SampleCount buckets of StatIntervalMs/SampleCount milliseconds each.
	StatIntervalMs int64
	// SampleCount is the number of buckets in the ring (defaults to 1).
	SampleCount int
	// MaxAllowedRtMs marks a completed call slow when its response time is
	// strictly greater than this value. Used only by the slow-ratio strategy.
	MaxAllowedRtMs int64
	// HalfOpenMaxProbes bounds how many probes may run concurrently in
	// HalfOpen. Zero defaults to 1 (single-probe recovery).
	HalfOpenMaxProbes int
	// HalfOpenTimeoutMs bounds the lifetime of a HalfOpen round: if probes do
	// not finish in time the round is abandoned and the breaker reopens. Zero
	// disables the bound.
	HalfOpenTimeoutMs int64
}

func validate(rule Rule) error {
	if rule.RetryTimeoutMs <= 0 {
		return fmt.Errorf("%w: RetryTimeoutMs must be positive", ErrInvalidRule)
	}
	if rule.StatIntervalMs <= 0 {
		return fmt.Errorf("%w: StatIntervalMs must be positive", ErrInvalidRule)
	}
	if rule.SampleCount < 0 {
		return fmt.Errorf("%w: SampleCount must not be negative", ErrInvalidRule)
	}
	if rule.MinRequestAmount < 0 {
		return fmt.Errorf("%w: MinRequestAmount must not be negative", ErrInvalidRule)
	}
	switch rule.Strategy {
	case StrategySlowRequestRatio, StrategyErrorRatio:
		if rule.Threshold < 0 || rule.Threshold >= 1 {
			return fmt.Errorf("%w: ratio Threshold must lie in [0,1)", ErrInvalidRule)
		}
		if rule.Strategy == StrategySlowRequestRatio && rule.MaxAllowedRtMs < 0 {
			return fmt.Errorf("%w: MaxAllowedRtMs must not be negative", ErrInvalidRule)
		}
	case StrategyErrorCount:
		if rule.Threshold < 1 || rule.Threshold != float64(int64(rule.Threshold)) {
			return fmt.Errorf("%w: error-count Threshold must be a positive integer", ErrInvalidRule)
		}
	default:
		return fmt.Errorf("%w: unknown strategy %v", ErrInvalidRule, rule.Strategy)
	}
	if rule.HalfOpenMaxProbes < 0 {
		return fmt.Errorf("%w: HalfOpenMaxProbes must not be negative", ErrInvalidRule)
	}
	if rule.HalfOpenTimeoutMs < 0 {
		return fmt.Errorf("%w: HalfOpenTimeoutMs must not be negative", ErrInvalidRule)
	}
	return nil
}
