package hpa

import (
	"fmt"
	"time"
)

const maxRetainedEvents = 100_000

// Engine is a stateful HPA decision calculator. It owns the two independent
// recommendation histories and the ledger of real scaling events.
//
// Engine is not safe for concurrent use; serialize Decide/RecordEvent calls
// from the control loop.
type Engine struct {
	config   Config
	behavior Behavior

	upHistory   []Recommendation
	downHistory []Recommendation
	events      []ScaleEvent
}

// NewEngine validates cfg and creates an engine.
func NewEngine(cfg Config) (*Engine, error) {
	normalized, err := cfg.normalize()
	if err != nil {
		return nil, err
	}

	behavior := DefaultBehavior()
	if normalized.Behavior != nil {
		behavior = normalized.Behavior.clone()
	}

	engine := &Engine{
		config:   normalized,
		behavior: behavior,
	}
	if len(normalized.InitialEvents) > 0 {
		engine.events = append(engine.events, normalized.InitialEvents...)
	}
	return engine, nil
}

// Config returns the normalized configuration.
func (e *Engine) Config() Config {
	cfg := e.config
	if cfg.Behavior != nil {
		behavior := cfg.Behavior.clone()
		cfg.Behavior = &behavior
	}
	return cfg
}

// Decide runs one full HPA decision cycle:
//
//	metrics -> tolerance/max -> stabilization window -> policies -> clamp
//
// If the final replica count differs from req.CurrentReplicas, the scaling
// action is appended to the event ledger before returning.
func (e *Engine) Decide(req Request) (Decision, error) {
	now := req.Now
	if now.IsZero() {
		now = time.Now()
	}
	if req.CurrentReplicas < 0 {
		return Decision{}, fmt.Errorf("%w: current replicas must be >= 0", ErrInvalidConfig)
	}

	e.prune(now)

	metricsResult, err := EstimateMetrics(req.CurrentReplicas, req.Pods, req.Metrics, now, e.config.Options)
	if err != nil {
		return Decision{}, err
	}

	decision := Decision{
		Now:                   now,
		CurrentReplicas:       req.CurrentReplicas,
		MetricDesiredReplicas: metricsResult.DesiredReplicas,
		StabilizedReplicas:    req.CurrentReplicas,
		DesiredReplicas:       req.CurrentReplicas,
		Direction:             DirectionNone,
		Metrics:               metricsResult.Recommendations,
	}

	switch {
	case metricsResult.DesiredReplicas > req.CurrentReplicas:
		decision.Direction = DirectionUp
		decision.StabilizedReplicas = e.stabilizeUp(now, metricsResult.DesiredReplicas)
		decision.DesiredReplicas = decision.StabilizedReplicas
		decision.Reason = "scaled up"
	case metricsResult.DesiredReplicas < req.CurrentReplicas:
		decision.Direction = DirectionDown
		decision.StabilizedReplicas = e.stabilizeDown(now, metricsResult.DesiredReplicas)
		decision.DesiredReplicas = decision.StabilizedReplicas
		decision.Reason = "scaled down"
	default:
		decision.Reason = "no change"
	}

	if decision.Direction != DirectionNone && decision.DesiredReplicas == req.CurrentReplicas {
		// Stabilization reduced the recommendation to the current replica
		// count, so no scaling action is possible in this cycle.
		decision.Direction = DirectionNone
		decision.Reason = "stabilized at current replica count"
	}

	applyPolicies(&decision, req.CurrentReplicas, e.events, e.behavior, now)

	preClamp := decision.DesiredReplicas
	decision.DesiredReplicas = clampInt32(decision.DesiredReplicas, e.config.MinReplicas, e.config.MaxReplicas)
	if decision.DesiredReplicas < 0 {
		decision.DesiredReplicas = 0
	}
	clamped := decision.DesiredReplicas != preClamp
	if clamped {
		if preClamp > e.config.MaxReplicas {
			decision.Reason = "clamped to maxReplicas"
		} else {
			decision.Reason = "clamped to minReplicas"
		}
	}

	if decision.DesiredReplicas != req.CurrentReplicas {
		e.events = append(e.events, ScaleEvent{
			Time:         now,
			FromReplicas: req.CurrentReplicas,
			ToReplicas:   decision.DesiredReplicas,
		})
	} else if decision.Direction != DirectionNone {
		// The metric direction could not produce an actual change (for
		// example, stabilization selected a value below the current count).
		decision.Direction = DirectionNone
		if !decision.PoliciesDisabled && !decision.PoliciesLimited && !clamped {
			decision.Reason = "held at current replica count"
		}
	}
	return decision, nil
}

func applyPolicies(decision *Decision, current int32, events []ScaleEvent, behavior Behavior, now time.Time) {
	switch decision.Direction {
	case DirectionUp:
		limit := ScaleUpLimit(current, events, behavior.ScaleUp, now)
		if !limit.Enabled {
			decision.PoliciesDisabled = true
			decision.DesiredReplicas = current
			decision.Reason = "scale up disabled by selectPolicy"
			return
		}
		if limit.HasLimit && decision.DesiredReplicas > limit.Replicas {
			decision.DesiredReplicas = limit.Replicas
			decision.PoliciesLimited = true
			decision.Reason = "scale up limited by policies"
		}
		if decision.DesiredReplicas < current {
			decision.DesiredReplicas = current
		}
	case DirectionDown:
		limit := ScaleDownLimit(current, events, behavior.ScaleDown, now)
		if !limit.Enabled {
			decision.PoliciesDisabled = true
			decision.DesiredReplicas = current
			decision.Reason = "scale down disabled by selectPolicy"
			return
		}
		if limit.HasLimit && decision.DesiredReplicas < limit.Replicas {
			decision.DesiredReplicas = limit.Replicas
			decision.PoliciesLimited = true
			decision.Reason = "scale down limited by policies"
		}
		if decision.DesiredReplicas > current {
			decision.DesiredReplicas = current
		}
	}
}

func (e *Engine) stabilizeUp(now time.Time, desired int32) int32 {
	window := seconds(e.behavior.ScaleUp.StabilizationWindowSeconds)
	if window <= 0 {
		e.upHistory = nil
		return desired
	}

	e.upHistory = append(e.upHistory, Recommendation{Time: now, Replicas: desired})
	e.upHistory = pruneRecommendations(e.upHistory, now, window)

	stable := desired
	for _, rec := range e.upHistory {
		if rec.Replicas < stable {
			stable = rec.Replicas
		}
	}
	return stable
}

func (e *Engine) stabilizeDown(now time.Time, desired int32) int32 {
	window := seconds(e.behavior.ScaleDown.StabilizationWindowSeconds)
	if window <= 0 {
		e.downHistory = nil
		return desired
	}

	e.downHistory = append(e.downHistory, Recommendation{Time: now, Replicas: desired})
	e.downHistory = pruneRecommendations(e.downHistory, now, window)

	stable := desired
	for _, rec := range e.downHistory {
		if rec.Replicas > stable {
			stable = rec.Replicas
		}
	}
	return stable
}

func (e *Engine) prune(now time.Time) {
	e.upHistory = pruneRecommendations(e.upHistory, now, seconds(e.behavior.ScaleUp.StabilizationWindowSeconds))
	e.downHistory = pruneRecommendations(e.downHistory, now, seconds(e.behavior.ScaleDown.StabilizationWindowSeconds))

	if horizon := e.maxPolicyPeriod(); horizon > 0 {
		cutoff := now.Add(-horizon)
		kept := e.events[:0]
		for _, event := range e.events {
			if !event.Time.Before(cutoff) && !event.Time.After(now) {
				kept = append(kept, event)
			}
		}
		e.events = kept
	}
	if len(e.events) > maxRetainedEvents {
		e.events = append([]ScaleEvent(nil), e.events[len(e.events)-maxRetainedEvents:]...)
	}
}

func (e *Engine) maxPolicyPeriod() time.Duration {
	var maxSeconds int32
	for _, rules := range []ScalingRules{e.behavior.ScaleUp, e.behavior.ScaleDown} {
		for _, policy := range rules.Policies {
			if policy.PeriodSeconds > maxSeconds {
				maxSeconds = policy.PeriodSeconds
			}
		}
	}
	return seconds(maxSeconds)
}

func pruneRecommendations(history []Recommendation, now time.Time, window time.Duration) []Recommendation {
	if window <= 0 {
		return nil
	}
	cutoff := now.Add(-window)
	kept := history[:0]
	for _, rec := range history {
		if !rec.Time.After(now) && !rec.Time.Before(cutoff) {
			kept = append(kept, rec)
		}
	}
	return kept
}

func seconds(v int32) time.Duration {
	return time.Duration(v) * time.Second
}

// RecordEvent appends an externally observed scaling action to the ledger.
// Control planes should call this when scaling is performed outside Decide,
// for example by another controller or during startup.
func (e *Engine) RecordEvent(event ScaleEvent) error {
	if event.FromReplicas < 0 || event.ToReplicas < 0 {
		return fmt.Errorf("%w: event replica counts must be >= 0", ErrInvalidConfig)
	}
	e.events = append(e.events, event)
	if len(e.events) > maxRetainedEvents {
		e.events = append([]ScaleEvent(nil), e.events[len(e.events)-maxRetainedEvents:]...)
	}
	return nil
}

// Events returns a copy of the event ledger in insertion order.
func (e *Engine) Events() []ScaleEvent {
	return append([]ScaleEvent(nil), e.events...)
}

// ScaleUpRecommendations returns a copy of the scale-up history.
func (e *Engine) ScaleUpRecommendations() []Recommendation {
	return append([]Recommendation(nil), e.upHistory...)
}

// ScaleDownRecommendations returns a copy of the scale-down history.
func (e *Engine) ScaleDownRecommendations() []Recommendation {
	return append([]Recommendation(nil), e.downHistory...)
}

// Reset clears both stabilization histories and the event ledger. The
// configuration is retained.
func (e *Engine) Reset() {
	e.upHistory = nil
	e.downHistory = nil
	e.events = nil
}
