package hpa

import (
	"errors"
	"fmt"
	"time"
)

// ErrNoMetrics is returned when a reconcile pass has no metric observations.
var ErrNoMetrics = errors.New("hpa: no metric observations")

// Autoscaler combines metric proposals, stabilization and rate limits into the
// final HPA v2 decision.
type Autoscaler struct {
	config      AutoscalerConfig
	stabilizer  *Stabilizer
	rateLimiter *RateLimiter
	podConfig   PodRatioConfig
}

// NewAutoscaler validates config and constructs an independent controller.
func NewAutoscaler(config AutoscalerConfig) (*Autoscaler, error) {
	if config.MinReplicas < 0 {
		return nil, fmt.Errorf("hpa: minReplicas must be non-negative")
	}
	if config.MaxReplicas < 1 || config.MaxReplicas < config.MinReplicas {
		return nil, fmt.Errorf("hpa: maxReplicas must be >= max(1, minReplicas)")
	}
	if err := config.ScaleUpRules.Validate(); err != nil {
		return nil, err
	}
	if err := config.ScaleDownRules.Validate(); err != nil {
		return nil, err
	}

	cpuInitializationPeriod := config.CPUInitializationPeriod
	if cpuInitializationPeriod == 0 {
		cpuInitializationPeriod = DefaultCPUInitializationPeriod
	} else if cpuInitializationPeriod < 0 {
		cpuInitializationPeriod = 0
	}
	initialReadinessDelay := config.InitialReadinessDelay
	if initialReadinessDelay == 0 {
		initialReadinessDelay = DefaultInitialReadinessDelay
	} else if initialReadinessDelay < 0 {
		initialReadinessDelay = 0
	}

	scaleDownWindow := config.ScaleDownStabilizationWindow
	if config.DisableScaleDownStabilization {
		scaleDownWindow = 0
	} else if scaleDownWindow == 0 {
		scaleDownWindow = DefaultScaleDownStabilizationWindow
	} else if scaleDownWindow < 0 {
		scaleDownWindow = 0
	}
	scaleUpWindow := config.ScaleUpStabilizationWindow
	if scaleUpWindow < 0 {
		scaleUpWindow = 0
	}

	normalized := config
	if config.Tolerance == 0 {
		normalized.Tolerance = DefaultTolerance
	}
	normalized.CPUInitializationPeriod = cpuInitializationPeriod
	normalized.InitialReadinessDelay = initialReadinessDelay
	normalized.ScaleUpStabilizationWindow = scaleUpWindow
	normalized.ScaleDownStabilizationWindow = scaleDownWindow
	normalized.DisableScaleDownStabilization = config.DisableScaleDownStabilization

	return &Autoscaler{
		config: normalized,
		stabilizer: NewStabilizer(
			scaleUpWindow,
			scaleDownWindow,
		),
		rateLimiter: NewRateLimiter(),
		podConfig: PodRatioConfig{
			Tolerance:               normalized.Tolerance,
			CPUInitializationPeriod: cpuInitializationPeriod,
			InitialReadinessDelay:   initialReadinessDelay,
		},
	}, nil
}

// Config returns the normalized controller configuration.
func (a *Autoscaler) Config() AutoscalerConfig {
	return a.config
}

// Stabilizer exposes the recommendation history for inspection and testing.
func (a *Autoscaler) Stabilizer() *Stabilizer {
	return a.stabilizer
}

// RateLimiter exposes the exact scale-event timeline used by this controller.
func (a *Autoscaler) RateLimiter() *RateLimiter {
	return a.rateLimiter
}

// Reconcile runs one full HPA v2 decision pass.
//
// The caller must record applied changes with RecordScale (or use
// ReconcileAndRecord) so subsequent rate-limit calculations see the exact
// event timeline. Stabilization history is maintained automatically on every
// call, using the raw (pre-normalization) recommendation.
func (a *Autoscaler) Reconcile(
	now time.Time,
	currentReplicas int32,
	observations []MetricObservation,
) (Decision, error) {
	decision := Decision{CurrentReplicas: currentReplicas, FinalReplicas: currentReplicas}
	if currentReplicas < 0 {
		return decision, fmt.Errorf("hpa: current replicas must be non-negative")
	}
	if len(observations) == 0 {
		return decision, ErrNoMetrics
	}

	raw := currentReplicas
	haveProposal := false
	anyNoData := false
	for i, observation := range observations {
		proposal, err := a.proposalFor(now, currentReplicas, i, observation)
		if err != nil {
			return decision, err
		}
		decision.Proposals = append(decision.Proposals, proposal)
		if proposal.NoData {
			anyNoData = true
			continue
		}
		if !haveProposal || proposal.DesiredReplicas > raw {
			raw = proposal.DesiredReplicas
			haveProposal = true
		}
	}
	if anyNoData && raw < currentReplicas {
		// A metric with no trustworthy data is a conservative floor; it must
		// not let another metric force a scale-down.
		raw = currentReplicas
	}

	decision.RawRecommendation = raw
	decision.StabilizedReplicas = a.stabilizer.Stabilize(now, currentReplicas, raw)
	decision.RateLimitedReplicas = decision.StabilizedReplicas
	if decision.StabilizedReplicas != decision.RawRecommendation {
		decision.LimitedBy = "stabilization"
	}

	direction := directionBetween(currentReplicas, decision.StabilizedReplicas)
	if direction != DirectionNone {
		rules := a.config.ScaleUpRules
		if direction == DirectionDown {
			rules = a.config.ScaleDownRules
		}
		limit, err := a.rateLimiter.Limit(now, currentReplicas, direction, rules)
		if err != nil {
			return decision, err
		}
		switch direction {
		case DirectionUp:
			if limit.AllowedLimit < decision.RateLimitedReplicas {
				decision.RateLimitedReplicas = limit.AllowedLimit
				decision.LimitedBy = "rate"
			}
		case DirectionDown:
			if limit.AllowedLimit > decision.RateLimitedReplicas {
				decision.RateLimitedReplicas = limit.AllowedLimit
				decision.LimitedBy = "rate"
			}
		}
	}
	a.pruneRateHistory(now)

	final := clamp(decision.RateLimitedReplicas, a.config.MinReplicas, a.config.MaxReplicas)
	switch {
	case final > decision.RateLimitedReplicas:
		decision.LimitedBy = "minReplicas"
	case final < decision.RateLimitedReplicas:
		decision.LimitedBy = "maxReplicas"
	}

	// HPA normally cannot produce a per-pod recommendation from zero because
	// zero times any ratio is zero. The controller defines the safe wake-up
	// edge: positive demand at zero replicas moves to one replica.
	if currentReplicas == 0 && decision.RawRecommendation > 0 && final < 1 && a.config.MaxReplicas >= 1 {
		final = 1
		decision.LimitedBy = "scale-from-zero"
	}

	decision.FinalReplicas = final
	decision.Direction = directionBetween(currentReplicas, final)
	return decision, nil
}

// ReconcileAndRecord performs Reconcile and, when it changes replicas, records
// currentReplicas -> FinalReplicas as an applied event. This is convenient for
// deterministic controller simulations; real callers should instead call
// RecordScale after the scale API succeeds.
func (a *Autoscaler) ReconcileAndRecord(
	now time.Time,
	currentReplicas int32,
	observations []MetricObservation,
) (Decision, error) {
	decision, err := a.Reconcile(now, currentReplicas, observations)
	if err == nil && decision.FinalReplicas != currentReplicas {
		a.rateLimiter.RecordChange(now, currentReplicas, decision.FinalReplicas)
	}
	return decision, err
}

// RecordScale records an actually applied replica change.
func (a *Autoscaler) RecordScale(at time.Time, from, to int32) {
	a.rateLimiter.RecordChange(at, from, to)
}

func (a *Autoscaler) proposalFor(
	now time.Time,
	currentReplicas int32,
	index int,
	observation MetricObservation,
) (MetricProposal, error) {
	name := observation.Name
	if name == "" {
		name = fmt.Sprintf("metric[%d]", index)
	}
	metricType := observation.Type
	if metricType == "" {
		if len(observation.Pods) > 0 {
			metricType = PodsMetric
		} else {
			metricType = ExternalMetric
		}
	}

	if observation.NoData {
		return MetricProposal{
			Name:            name,
			Type:            metricType,
			DesiredReplicas: currentReplicas,
			NoData:          true,
		}, nil
	}

	if len(observation.Pods) > 0 {
		result, err := a.podConfigCalculator().Calculate(
			now,
			currentReplicas,
			observation.TargetValue,
			observation.Pods,
		)
		if err != nil {
			return MetricProposal{}, fmt.Errorf("%s: %w", name, err)
		}
		return MetricProposal{
			Name:            name,
			Type:            metricType,
			DesiredReplicas: result.DesiredReplicas,
			Ratio:           result.UsageRatio,
			WithinTolerance: result.WithinTolerance,
			NoData:          result.ClassName == "no-data" || result.ClassName == "no-ready-pods",
			Pods:            result.Classifications,
		}, nil
	}

	desired, ratio, err := CalculateAverageMetricReplicas(
		currentReplicas,
		observation.CurrentValue,
		observation.TargetValue,
		a.podConfig.Tolerance,
	)
	if err != nil {
		return MetricProposal{}, fmt.Errorf("%s: %w", name, err)
	}
	return MetricProposal{
		Name:            name,
		Type:            metricType,
		DesiredReplicas: desired,
		Ratio:           ratio,
		WithinTolerance: withinTolerance(ratio, effectiveTolerance(a.podConfig.Tolerance)),
	}, nil
}

func (a *Autoscaler) podConfigCalculator() PodRatioCalculator {
	return NewPodRatioCalculator(a.podConfig)
}

func (a *Autoscaler) pruneRateHistory(now time.Time) {
	retention := rulesRetention(a.config.ScaleUpRules)
	if down := rulesRetention(a.config.ScaleDownRules); down > retention {
		retention = down
	}
	if retention > 0 {
		a.rateLimiter.Prune(now, retention)
	}
}

func rulesRetention(rules ScalingRules) time.Duration {
	if rules.SelectPolicy == DisabledPolicy {
		return 0
	}
	periods := rules.Policies
	if len(periods) == 0 {
		up := DefaultScaleUpRules()
		down := DefaultScaleDownRules()
		retention := rulesRetention(up)
		if candidate := rulesRetention(down); candidate > retention {
			retention = candidate
		}
		return retention
	}
	var maxPeriod int32
	for _, policy := range periods {
		if policy.PeriodSeconds > maxPeriod {
			maxPeriod = policy.PeriodSeconds
		}
	}
	return time.Duration(maxPeriod) * time.Second
}

func directionBetween(from, to int32) ScaleDirection {
	switch {
	case to > from:
		return DirectionUp
	case to < from:
		return DirectionDown
	default:
		return DirectionNone
	}
}

func clamp(replicas, minReplicas, maxReplicas int32) int32 {
	if replicas < minReplicas {
		replicas = minReplicas
	}
	if replicas > maxReplicas {
		replicas = maxReplicas
	}
	return replicas
}

// ClampReplicas applies the hard HPA replica bounds. It supports
// minReplicas == 0 for scale-to-zero.
func ClampReplicas(replicas, minReplicas, maxReplicas int32) int32 {
	return clamp(replicas, minReplicas, maxReplicas)
}
