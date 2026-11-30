package hpa

import (
	"errors"
	"fmt"
	"math"
	"time"
)

var (
	// ErrInvalidTarget is returned when a metric with usable samples has a
	// non-positive target.
	ErrInvalidTarget = errors.New("hpa: metric target must be positive")
	// ErrInvalidUsage is returned for negative or non-finite metric usage.
	ErrInvalidUsage = errors.New("hpa: metric usage must be finite and non-negative")
)

// PodRatioCalculator evaluates a per-pod metric using HPA v2's conservative
// missing/unready fallback rules.
type PodRatioCalculator struct {
	Config PodRatioConfig
}

// NewPodRatioCalculator returns a calculator with the supplied config.
func NewPodRatioCalculator(config PodRatioConfig) PodRatioCalculator {
	return PodRatioCalculator{Config: config}
}

// ClassifyPod applies v2 pod filtering. A pod is Ignored when explicitly
// ignored, or when it is unready and still inside its startup protection
// window. Missing means no sample was collected. Ready and Unready describe
// sampled pods.
func ClassifyPod(pod PodMetric, now time.Time, config PodRatioConfig) PodClass {
	if pod.Ignore {
		return PodIgnored
	}
	if !pod.Ready && !pod.StartTime.IsZero() {
		protection := config.CPUInitializationPeriod
		if config.InitialReadinessDelay > protection {
			protection = config.InitialReadinessDelay
		}
		if protection > 0 && pod.StartTime.Add(protection).After(now) {
			return PodIgnored
		}
	}
	if !pod.HasMetric {
		return PodMissing
	}
	if pod.Ready {
		return PodReady
	}
	return PodUnready
}

// CalculatePodRatio evaluates one per-pod metric against targetUsage.
func CalculatePodRatio(
	now time.Time,
	currentReplicas int32,
	targetUsage float64,
	pods []PodMetric,
	config PodRatioConfig,
) (PodRatioResult, error) {
	return NewPodRatioCalculator(config).Calculate(now, currentReplicas, targetUsage, pods)
}

// Calculate evaluates one per-pod metric against targetUsage.
//
// The implementation follows the v2 safety rules:
//   - ignored pods are removed from both numerator and denominator;
//   - pods without samples are held aside until direction is known;
//   - when scaling up they consume 0% of their target;
//   - when scaling down they consume 100% of their target;
//   - unready pods are only allowed to influence an upward recommendation,
//     where their usage is replaced by zero before the final calculation.
func (c PodRatioCalculator) Calculate(
	now time.Time,
	currentReplicas int32,
	targetUsage float64,
	pods []PodMetric,
) (PodRatioResult, error) {
	if currentReplicas < 0 {
		return PodRatioResult{}, fmt.Errorf("hpa: current replicas must be non-negative")
	}
	if targetUsage < 0 || math.IsNaN(targetUsage) || math.IsInf(targetUsage, 0) {
		return PodRatioResult{CurrentReplicas: currentReplicas, DesiredReplicas: currentReplicas}, ErrInvalidTarget
	}

	result := PodRatioResult{
		CurrentReplicas: currentReplicas,
		DesiredReplicas: currentReplicas,
		MissingFallback: "none",
	}
	tolerance := effectiveTolerance(c.Config.Tolerance)

	var readyValues, unreadyValues []podValue
	var missingTargets []float64

	for _, pod := range pods {
		class := ClassifyPod(pod, now, c.Config)
		switch class {
		case PodIgnored:
			result.Classifications.Ignored = append(result.Classifications.Ignored, pod.Name)
		case PodMissing:
			result.Classifications.Missing = append(result.Classifications.Missing, pod.Name)
			target := podTarget(pod, targetUsage)
			missingTargets = append(missingTargets, target)
		case PodReady:
			result.Classifications.Ready = append(result.Classifications.Ready, pod.Name)
			target := podTarget(pod, targetUsage)
			if err := validateSample(pod.Usage, target); err != nil {
				return result, err
			}
			readyValues = append(readyValues, podValue{class: class, usage: pod.Usage, target: target})
		case PodUnready:
			result.Classifications.Unready = append(result.Classifications.Unready, pod.Name)
			target := podTarget(pod, targetUsage)
			if err := validateSample(pod.Usage, target); err != nil {
				return result, err
			}
			unreadyValues = append(unreadyValues, podValue{class: class, usage: pod.Usage, target: target})
		}
	}

	values := append(append([]podValue(nil), readyValues...), unreadyValues...)
	if len(values) == 0 {
		result.ClassName = "no-data"
		return result, nil
	}

	knownUsage, knownTarget, err := totals(values)
	if err != nil {
		return result, err
	}
	if knownTarget <= 0 {
		return result, ErrInvalidTarget
	}

	initialRatio := knownUsage / knownTarget
	result.InitialUsageRatio = initialRatio
	result.UsageRatio = initialRatio
	result.WithinTolerance = withinTolerance(initialRatio, tolerance)

	result.ScaleUpWithUnready = len(unreadyValues) > 0 && initialRatio > 1.0

	// There is no need to apply missing/unready corrections when neither
	// special class is present.
	if !result.ScaleUpWithUnready && len(missingTargets) == 0 {
		result.DesiredReplicas = replicasFromRatio(initialRatio, int32(len(readyValues)), currentReplicas, tolerance)
		result.WithinTolerance = withinTolerance(initialRatio, tolerance)
		result.ClassName = "standard"
		return result, nil
	}

	if len(readyValues) == 0 {
		// Unready pods must never create a downward recommendation on their
		// own. With no ready denominator there is no trustworthy signal.
		result.ClassName = "no-ready-pods"
		return result, nil
	}

	if len(missingTargets) > 0 && initialRatio == 1.0 {
		// A missing pod cannot move a ratio that is already exactly on target.
		result.WithinTolerance = true
		result.ClassName = "on-target"
		return result, nil
	}

	adjusted := append([]podValue(nil), values...)
	if len(missingTargets) > 0 {
		switch {
		case initialRatio < 1.0:
			result.MissingFallback = "100%"
			for _, target := range missingTargets {
				if target <= 0 {
					return result, ErrInvalidTarget
				}
				adjusted = append(adjusted, podValue{class: PodMissing, usage: target, target: target})
			}
		case initialRatio > 1.0:
			result.MissingFallback = "0%"
			for _, target := range missingTargets {
				if target <= 0 {
					return result, ErrInvalidTarget
				}
				adjusted = append(adjusted, podValue{class: PodMissing, usage: 0, target: target})
			}
		}
	}

	if result.ScaleUpWithUnready {
		for i := range adjusted {
			if adjusted[i].class == PodUnready {
				adjusted[i].usage = 0
			}
		}
	}

	adjustedUsage, adjustedTarget, err := totals(adjusted)
	if err != nil {
		return result, err
	}
	if adjustedTarget <= 0 {
		return result, ErrInvalidTarget
	}
	ratio := adjustedUsage / adjustedTarget
	result.UsageRatio = ratio
	result.WithinTolerance = withinTolerance(ratio, tolerance)

	if result.WithinTolerance ||
		(initialRatio < 1.0 && ratio > 1.0) ||
		(initialRatio > 1.0 && ratio < 1.0) {
		result.DesiredReplicas = currentReplicas
		result.ClassName = "tolerance-or-direction-flip"
		return result, nil
	}

	desired := replicasFromRatio(ratio, int32(len(adjusted)), currentReplicas, tolerance)
	if (ratio < 1.0 && desired > currentReplicas) || (ratio > 1.0 && desired < currentReplicas) {
		// A fallback must not reverse the direction implied by the metric.
		desired = currentReplicas
	}
	result.DesiredReplicas = desired
	result.ClassName = "fallback"
	return result, nil
}

func validateSample(usage, target float64) error {
	if usage < 0 || math.IsNaN(usage) || math.IsInf(usage, 0) {
		return ErrInvalidUsage
	}
	if target < 0 || math.IsNaN(target) || math.IsInf(target, 0) {
		return ErrInvalidTarget
	}
	return nil
}

type podValue struct {
	class  PodClass
	usage  float64
	target float64
}

func totals(values []podValue) (float64, float64, error) {
	var usage, target float64
	for _, value := range values {
		if err := validateSample(value.usage, value.target); err != nil {
			return 0, 0, err
		}
		usage += value.usage
		target += value.target
	}
	return usage, target, nil
}

func podTarget(pod PodMetric, fallback float64) float64 {
	if pod.TargetUsage > 0 {
		return pod.TargetUsage
	}
	return fallback
}

func effectiveTolerance(tolerance float64) float64 {
	switch {
	case tolerance == 0:
		return DefaultTolerance
	case tolerance < 0 || math.IsNaN(tolerance):
		return 0
	default:
		return tolerance
	}
}

// WithinTolerance reports whether ratio is inside the symmetric dead band.
// A zero tolerance selects DefaultTolerance; a negative tolerance disables it.
func WithinTolerance(ratio, tolerance float64) bool {
	return withinTolerance(ratio, effectiveTolerance(tolerance))
}

func withinTolerance(ratio, tolerance float64) bool {
	if math.IsNaN(ratio) || math.IsInf(ratio, 0) {
		return false
	}
	// The small epsilon makes exactly 10% boundaries inclusive even when the
	// binary floating-point representation lands a few ULPs outside.
	const epsilon = 1e-9
	return math.Abs(ratio-1.0) <= tolerance+epsilon
}

func replicasFromRatio(ratio float64, base int32, current int32, tolerance float64) int32 {
	if withinTolerance(ratio, tolerance) {
		return current
	}
	value := math.Ceil(ratio * float64(base))
	switch {
	case value <= 0:
		if current == 0 && ratio > 1.0+tolerance {
			return 1
		}
		return 0
	case value >= math.MaxInt32:
		return math.MaxInt32
	default:
		desired := int32(value)
		if current == 0 && ratio > 1.0+tolerance && desired < 1 {
			return 1
		}
		return desired
	}
}

// CalculateAverageMetricReplicas computes the proposal for an Object or
// External metric (or any aggregate metric).
func CalculateAverageMetricReplicas(
	currentReplicas int32,
	currentValue, targetValue, tolerance float64,
) (int32, float64, error) {
	if currentReplicas < 0 {
		return 0, 0, fmt.Errorf("hpa: current replicas must be non-negative")
	}
	if targetValue <= 0 || math.IsNaN(targetValue) || math.IsInf(targetValue, 0) {
		return currentReplicas, 0, ErrInvalidTarget
	}
	if currentValue < 0 || math.IsNaN(currentValue) || math.IsInf(currentValue, 0) {
		return currentReplicas, 0, ErrInvalidUsage
	}
	ratio := currentValue / targetValue
	tol := effectiveTolerance(tolerance)
	return replicasFromRatio(ratio, currentReplicas, currentReplicas, tol), ratio, nil
}
