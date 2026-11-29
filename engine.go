package hpa

import (
	"fmt"
	"math"
	"sync"
	"time"
)

type normalizedConfig struct {
	minReplicas int32
	maxReplicas int32
	tolerance   float64

	cpuInitPeriod  time.Duration
	readinessDelay time.Duration

	scaleUpWindow     time.Duration
	scaleDownWindow   time.Duration
	scaleUpPolicies   []ScalingPolicy
	scaleDownPolicies []ScalingPolicy
	scaleUpSelect     SelectPolicy
	scaleDownSelect   SelectPolicy
}

// Engine is a stateful HPA v2 decision engine. It is safe for concurrent use.
type Engine struct {
	mu     sync.Mutex
	config normalizedConfig
	clock  Clock

	recommendations []Recommendation
	events          []ScaleEvent
}

// NewEngine validates config and constructs an engine backed by the real
// clock. Use WithClock or an Input.Now value for deterministic tests.
func NewEngine(config Config, options ...Option) (*Engine, error) {
	normalized, err := normalizeConfig(config)
	if err != nil {
		return nil, err
	}

	engine := &Engine{
		config: normalized,
		clock:  realClock{},
	}
	for _, option := range options {
		if option != nil {
			option(engine)
		}
	}
	return engine, nil
}

func normalizeConfig(config Config) (normalizedConfig, error) {
	if config.MinReplicas < 0 {
		return normalizedConfig{}, fmt.Errorf("hpa: MinReplicas must not be negative")
	}
	if config.MaxReplicas <= 0 {
		return normalizedConfig{}, fmt.Errorf("hpa: MaxReplicas must be greater than zero")
	}
	if config.MaxReplicas < config.MinReplicas {
		return normalizedConfig{}, fmt.Errorf("hpa: MaxReplicas must be greater than or equal to MinReplicas")
	}

	tolerance := config.Tolerance
	if config.ToleranceOverride != nil {
		tolerance = *config.ToleranceOverride
	} else if tolerance <= 0 {
		tolerance = DefaultTolerance
	}
	if tolerance < 0 || math.IsNaN(tolerance) || math.IsInf(tolerance, 0) {
		return normalizedConfig{}, fmt.Errorf("hpa: tolerance must be a finite, non-negative number")
	}

	cpuInitPeriod := config.CPUInitializationPeriod
	if cpuInitPeriod < 0 {
		return normalizedConfig{}, fmt.Errorf("hpa: CPUInitializationPeriod must not be negative")
	}
	if cpuInitPeriod == 0 {
		cpuInitPeriod = DefaultCPUInitializationPeriod
	}
	readinessDelay := config.InitialReadinessDelay
	if readinessDelay < 0 {
		return normalizedConfig{}, fmt.Errorf("hpa: InitialReadinessDelay must not be negative")
	}
	if readinessDelay == 0 {
		readinessDelay = DefaultInitialReadinessDelay
	}

	upWindow, err := resolveWindow(config.ScaleUp, 0)
	if err != nil {
		return normalizedConfig{}, err
	}
	downWindow, err := resolveWindow(config.ScaleDown, DefaultScaleDownStabilization)
	if err != nil {
		return normalizedConfig{}, err
	}

	upPolicies, upSelect, err := normalizeScalingRules(config.ScaleUp)
	if err != nil {
		return normalizedConfig{}, err
	}
	downPolicies, downSelect, err := normalizeScalingRules(config.ScaleDown)
	if err != nil {
		return normalizedConfig{}, err
	}

	return normalizedConfig{
		minReplicas: config.MinReplicas,
		maxReplicas: config.MaxReplicas,
		tolerance:   tolerance,

		cpuInitPeriod:  cpuInitPeriod,
		readinessDelay: readinessDelay,

		scaleUpWindow:     upWindow,
		scaleDownWindow:   downWindow,
		scaleUpPolicies:   upPolicies,
		scaleDownPolicies: downPolicies,
		scaleUpSelect:     upSelect,
		scaleDownSelect:   downSelect,
	}, nil
}

func resolveWindow(rules ScalingRules, defaultValue time.Duration) (time.Duration, error) {
	if rules.StabilizationWindowSeconds != nil {
		if *rules.StabilizationWindowSeconds < 0 {
			return 0, fmt.Errorf("hpa: stabilizationWindowSeconds must not be negative")
		}
		return time.Duration(*rules.StabilizationWindowSeconds) * time.Second, nil
	}
	if rules.StabilizationWindow < 0 {
		return 0, fmt.Errorf("hpa: stabilization window must not be negative")
	}
	if rules.StabilizationWindow == 0 {
		return defaultValue, nil
	}
	return rules.StabilizationWindow, nil
}

func normalizeScalingRules(rules ScalingRules) ([]ScalingPolicy, SelectPolicy, error) {
	selectPolicy := rules.SelectPolicy
	if selectPolicy == "" {
		selectPolicy = SelectMax
	}
	switch selectPolicy {
	case SelectMax, SelectMin, SelectDisabled:
	default:
		return nil, "", fmt.Errorf("hpa: unsupported selectPolicy %q", rules.SelectPolicy)
	}

	policies := make([]ScalingPolicy, len(rules.Policies))
	for i, policy := range rules.Policies {
		switch policy.Type {
		case PodsPolicy, "pods":
			policies[i].Type = PodsPolicy
		case PercentPolicy, "percent":
			policies[i].Type = PercentPolicy
		default:
			return nil, "", fmt.Errorf("hpa: unsupported scaling policy type %q", policy.Type)
		}
		if policy.Value <= 0 {
			return nil, "", fmt.Errorf("hpa: scaling policy value must be greater than zero")
		}
		if policy.PeriodSeconds <= 0 {
			return nil, "", fmt.Errorf("hpa: scaling policy periodSeconds must be greater than zero")
		}
		policies[i].Value = policy.Value
		policies[i].PeriodSeconds = policy.PeriodSeconds
	}

	return policies, selectPolicy, nil
}

// Reconcile evaluates one observation and returns the replica decision.
func (engine *Engine) Reconcile(input Input) (Decision, error) {
	if engine == nil {
		return Decision{}, fmt.Errorf("hpa: nil engine")
	}

	engine.mu.Lock()
	defer engine.mu.Unlock()

	if input.CurrentReplicas < 0 {
		return Decision{}, fmt.Errorf("hpa: current replicas must not be negative")
	}
	now := input.Now
	if now.IsZero() {
		now = engine.clock.Now()
	}

	metricOptions := MetricOptions{
		ToleranceOverride:       floatPointer(engine.config.tolerance),
		CPUInitializationPeriod: engine.config.cpuInitPeriod,
		InitialReadinessDelay:   engine.config.readinessDelay,
		Now:                     now,
		nowSet:                  true,
	}

	metrics := make([]MetricResult, 0, len(input.Metrics))
	rawRecommendation := input.CurrentReplicas
	hasRawRecommendation := false
	missingMetrics := false

	for _, reading := range input.Metrics {
		result, err := CalculateMetricReplicas(
			reading,
			input.Pods,
			input.CurrentReplicas,
			metricOptions,
		)
		if err != nil {
			return Decision{}, err
		}
		metrics = append(metrics, result)
		if result.Missing {
			missingMetrics = true
			continue
		}
		if !hasRawRecommendation || result.DesiredReplicas > rawRecommendation {
			rawRecommendation = result.DesiredReplicas
			hasRawRecommendation = true
		}
	}
	if missingMetrics && rawRecommendation < input.CurrentReplicas {
		rawRecommendation = input.CurrentReplicas
	}

	engine.pruneRecommendations(now)
	rawDirection := directionOf(input.CurrentReplicas, rawRecommendation)
	stabilized := stabilizeRecommendation(
		input.CurrentReplicas,
		rawRecommendation,
		rawDirection,
		engine.recommendations,
		engine.config.scaleUpWindow,
		engine.config.scaleDownWindow,
		now,
	)
	if rawDirection == ScaleUp && stabilized < input.CurrentReplicas {
		stabilized = input.CurrentReplicas
	}
	if rawDirection == ScaleDown && stabilized > input.CurrentReplicas {
		stabilized = input.CurrentReplicas
	}

	if rawDirection != ScaleNone {
		engine.recommendations = append(engine.recommendations, Recommendation{
			At:        now,
			Replicas:  rawRecommendation,
			Direction: rawDirection,
		})
	}

	direction := directionOf(input.CurrentReplicas, stabilized)
	rateLimited := stabilized
	reason := "stabilized recommendation"

	switch direction {
	case ScaleUp:
		if engine.config.scaleUpSelect == SelectDisabled {
			rateLimited = input.CurrentReplicas
			reason = "scale-up disabled by policy selector"
		} else {
			limited, err := ApplyScalingPolicies(
				input.CurrentReplicas,
				stabilized,
				engine.config.scaleUpPolicies,
				engine.config.scaleUpSelect,
				engine.events,
				now,
			)
			if err != nil {
				return Decision{}, err
			}
			rateLimited = limited
			reason = "scale-up policy applied"
		}
	case ScaleDown:
		if engine.config.scaleDownSelect == SelectDisabled {
			rateLimited = input.CurrentReplicas
			reason = "scale-down disabled by policy selector"
		} else {
			limited, err := ApplyScalingPolicies(
				input.CurrentReplicas,
				stabilized,
				engine.config.scaleDownPolicies,
				engine.config.scaleDownSelect,
				engine.events,
				now,
			)
			if err != nil {
				return Decision{}, err
			}
			rateLimited = limited
			reason = "scale-down policy applied"
		}
	default:
		reason = "no scaling required"
	}

	desired := clampReplicas(rateLimited, engine.config.minReplicas, engine.config.maxReplicas)
	finalDirection := directionOf(input.CurrentReplicas, desired)
	if finalDirection == ScaleNone {
		if direction != ScaleNone {
			reason = "clamped to current replicas"
		}
	} else {
		engine.events = append(engine.events, ScaleEvent{
			At:        now,
			Direction: finalDirection,
			Delta:     absInt32(desired - input.CurrentReplicas),
			From:      input.CurrentReplicas,
			To:        desired,
		})
	}
	engine.pruneEvents(now)

	return Decision{
		Now:                       now,
		CurrentReplicas:           input.CurrentReplicas,
		RawRecommendation:         rawRecommendation,
		StabilizedRecommendation:  stabilized,
		RateLimitedRecommendation: rateLimited,
		DesiredReplicas:           desired,
		Direction:                 finalDirection,
		MissingMetrics:            missingMetrics,
		Metrics:                   metrics,
		Reason:                    reason,
	}, nil
}

// Decide is an alias for Reconcile.
func (engine *Engine) Decide(input Input) (Decision, error) {
	return engine.Reconcile(input)
}

// ReconcileAt evaluates an observation at an explicit time.
func (engine *Engine) ReconcileAt(now time.Time, input Input) (Decision, error) {
	input.Now = now
	return engine.Reconcile(input)
}

func stabilizeRecommendation(
	currentReplicas int32,
	recommendation int32,
	direction Direction,
	history []Recommendation,
	scaleUpWindow time.Duration,
	scaleDownWindow time.Duration,
	now time.Time,
) int32 {
	switch direction {
	case ScaleUp:
		if scaleUpWindow <= 0 {
			return recommendation
		}
		for _, entry := range history {
			if entry.Direction != ScaleUp || recommendationAge(entry.At, now) >= scaleUpWindow {
				continue
			}
			if entry.Replicas < recommendation {
				recommendation = entry.Replicas
			}
		}
	case ScaleDown:
		if scaleDownWindow <= 0 {
			return recommendation
		}
		for _, entry := range history {
			if entry.Direction != ScaleDown || recommendationAge(entry.At, now) >= scaleDownWindow {
				continue
			}
			if entry.Replicas > recommendation {
				recommendation = entry.Replicas
			}
		}
	}
	return recommendation
}

func recommendationAge(at, now time.Time) time.Duration {
	age := now.Sub(at)
	if age < 0 {
		return 0
	}
	return age
}

func (engine *Engine) pruneRecommendations(now time.Time) {
	kept := engine.recommendations[:0]
	for _, entry := range engine.recommendations {
		window := engine.config.scaleUpWindow
		if entry.Direction == ScaleDown {
			window = engine.config.scaleDownWindow
		}
		if window > 0 && recommendationAge(entry.At, now) < window {
			kept = append(kept, entry)
		}
	}
	engine.recommendations = kept
}

func (engine *Engine) pruneEvents(now time.Time) {
	maxPeriod := maxPolicyPeriod(engine.config.scaleUpPolicies)
	if period := maxPolicyPeriod(engine.config.scaleDownPolicies); period > maxPeriod {
		maxPeriod = period
	}
	if maxPeriod <= 0 {
		engine.events = engine.events[:0]
		return
	}

	kept := engine.events[:0]
	for _, event := range engine.events {
		if recommendationAge(event.At, now) < maxPeriod {
			kept = append(kept, event)
		}
	}
	engine.events = kept
}

// Recommendations returns a copy of the stabilization history.
func (engine *Engine) Recommendations() []Recommendation {
	if engine == nil {
		return nil
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()

	history := make([]Recommendation, len(engine.recommendations))
	copy(history, engine.recommendations)
	return history
}

// ScaleEvents returns a copy of the actual-change history used by rate limits.
func (engine *Engine) ScaleEvents() []ScaleEvent {
	if engine == nil {
		return nil
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()

	events := make([]ScaleEvent, len(engine.events))
	copy(events, engine.events)
	return events
}

// ResetHistory clears stabilization and rate-limit state.
func (engine *Engine) ResetHistory() {
	if engine == nil {
		return
	}
	engine.mu.Lock()
	defer engine.mu.Unlock()
	engine.recommendations = nil
	engine.events = nil
}

func directionOf(current, desired int32) Direction {
	switch {
	case desired > current:
		return ScaleUp
	case desired < current:
		return ScaleDown
	default:
		return ScaleNone
	}
}

func clampReplicas(replicas, minimum, maximum int32) int32 {
	if replicas < minimum {
		return minimum
	}
	if replicas > maximum {
		return maximum
	}
	return replicas
}

func absInt32(value int32) int32 {
	if value < 0 {
		return -value
	}
	return value
}

func maxPolicyPeriod(policies []ScalingPolicy) time.Duration {
	var maximum time.Duration
	for _, policy := range policies {
		period := time.Duration(policy.PeriodSeconds) * time.Second
		if period > maximum {
			maximum = period
		}
	}
	return maximum
}

func floatPointer(value float64) *float64 {
	return &value
}

// Seconds returns a pointer suitable for StabilizationWindowSeconds.
func Seconds(value int32) *int32 {
	return &value
}

// Float64 returns a pointer suitable for ToleranceOverride.
func Float64(value float64) *float64 {
	return &value
}
