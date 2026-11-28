package hpa

import (
	"fmt"
	"math"
	"strings"
	"time"
)

type podSample struct {
	value   float64
	request float64
}

type podPartition struct {
	included []podSample
	missing  []podSample
	// young pods are missing an observation but are still inside
	// InitialReadinessDelay. They are excluded from the metric average but are
	// still existing replicas for scale-down safety.
	young int
	// ignored pods are terminating or finished and are not replicas at all.
	ignored int
}

// partitionPods classifies every pod into one of three buckets.
//
//   - included: ready, has an observation, and is not excluded by the
//     cold-start rule. Its observation participates in the average.
//   - missing: ready without an observation, unready, cold-starting, or a
//     utilization pod without a positive request. These pods are filled in
//     asymmetrically depending on the scaling direction.
//   - young: missing an observation but still inside InitialReadinessDelay;
//     excluded from the average but still an existing replica.
//   - ignored: terminating/finished pods, which are not replicas at all.
func partitionPods(pods []Pod, values, requests map[string]float64, now time.Time, opts Options, requireRequest, coldCPU bool) podPartition {
	var result podPartition
	for _, pod := range pods {
		if pod.Phase == PodSucceeded || pod.Phase == PodFailed {
			result.ignored++
			continue
		}
		if pod.isDeleting() {
			result.ignored++
			continue
		}

		value, hasValue := values[pod.Name]
		request := requests[pod.Name]
		ready := pod.isReady()
		coldStart := coldCPU && pod.startedWithin(now, opts.CPUInitializationPeriod)
		fresh := pod.startedWithin(now, opts.InitialReadinessDelay)

		switch {
		case !ready && !hasValue && fresh:
			// A not-yet-ready pod that has not published a metric yet is
			// simply too young to judge.
			result.young++
		case !ready:
			result.missing = append(result.missing, podSample{value: value, request: request})
		case !hasValue && fresh:
			// Retry after the readiness delay has elapsed.
			result.young++
		case !hasValue:
			result.missing = append(result.missing, podSample{request: request})
		case coldStart:
			// A CPU cold-start sample is a known spike; ignore the sample but
			// keep the pod in the conservative accounting.
			result.missing = append(result.missing, podSample{value: value, request: request})
		case requireRequest && request <= 0:
			// Without a request the utilization cannot be normalized.
			result.missing = append(result.missing, podSample{value: value, request: request})
		default:
			result.included = append(result.included, podSample{value: value, request: request})
		}
	}
	return result
}

// CalculateMetric evaluates one metric independently of all others.
func CalculateMetric(currentReplicas int32, pods []Pod, metric Metric, now time.Time, opts Options) (MetricRecommendation, error) {
	if currentReplicas < 0 {
		return MetricRecommendation{}, fmt.Errorf("%w: current replicas must be >= 0", ErrInvalidConfig)
	}
	opts = opts.normalized()
	if now.IsZero() {
		now = time.Now()
	}
	if err := metric.Spec.validate(); err != nil {
		return MetricRecommendation{}, err
	}

	switch metric.Spec.Type {
	case ResourceMetric:
		if metric.Spec.TargetType == UtilizationTarget {
			return calculateResourceUtilization(currentReplicas, pods, metric, now, opts)
		}
		return calculateAverageMetric(currentReplicas, pods, metric, now, opts, isCPUResource(metric.Spec))
	case PodsMetric:
		return calculateAverageMetric(currentReplicas, pods, metric, now, opts, false)
	case ObjectMetric, ExternalMetric:
		return calculateScalarMetric(currentReplicas, metric, opts)
	default:
		return MetricRecommendation{}, fmt.Errorf("%w: unknown metric type %q", ErrInvalidMetric, metric.Spec.Type)
	}
}

// EstimateMetrics evaluates every metric and reduces their recommendations
// with max, as required by the HPA algorithm. It does not apply stabilization
// windows or scaling policies.
func EstimateMetrics(currentReplicas int32, pods []Pod, metrics []Metric, now time.Time, opts Options) (MetricsResult, error) {
	if currentReplicas < 0 {
		return MetricsResult{}, fmt.Errorf("%w: current replicas must be >= 0", ErrInvalidConfig)
	}
	opts = opts.normalized()
	if now.IsZero() {
		now = time.Now()
	}

	result := MetricsResult{
		DesiredReplicas: currentReplicas,
		Recommendations: make([]MetricRecommendation, 0, len(metrics)),
	}
	if len(metrics) == 0 {
		return result, nil
	}

	best := int32(-1)
	for _, metric := range metrics {
		rec, err := CalculateMetric(currentReplicas, pods, metric, now, opts)
		if err != nil {
			return result, err
		}
		result.Recommendations = append(result.Recommendations, rec)
		if rec.DesiredReplicas > best {
			best = rec.DesiredReplicas
		}
	}
	if best < 0 {
		best = currentReplicas
	}
	result.DesiredReplicas = best
	return result, nil
}

func calculateResourceUtilization(currentReplicas int32, pods []Pod, metric Metric, now time.Time, opts Options) (MetricRecommendation, error) {
	targetFraction := float64(metric.Spec.TargetUtilization) / 100.0
	part := partitionPods(pods, metric.PodValues, metric.Requests, now, opts, true, isCPUResource(metric.Spec))

	rec := MetricRecommendation{
		Spec:            metric.Spec,
		DesiredReplicas: currentReplicas,
		TargetValue:     targetFraction,
		IncludedPods:    len(part.included),
		MissingPods:     len(part.missing),
		IgnoredPods:     part.ignored + part.young,
	}
	if len(part.included) == 0 {
		rec.Reason = "no ready pods with usable metrics"
		return rec, nil
	}

	var usage, requests float64
	for _, sample := range part.included {
		usage += sample.value
		requests += sample.request
	}
	if requests <= 0 {
		rec.Reason = "no usable resource requests"
		return rec, nil
	}

	observed := usage / requests
	ratio := observed / targetFraction
	rec.CurrentValue = observed
	rec.Ratio = ratio

	if math.IsNaN(ratio) {
		rec.Reason = "metric ratio is not a number"
		return rec, nil
	}
	if withinTolerance(ratio, opts.Tolerance) {
		rec.WithinTolerance = true
		rec.Reason = "ratio within tolerance"
		return rec, nil
	}

	// A missing pod is charged its own request at 100% utilization for the
	// scale-down branch. When the request is unknown, the ready-pod average is
	// the least surprising fallback.
	averageRequest := requests / float64(len(part.included))
	var missingRequest float64
	for _, sample := range part.missing {
		if sample.request > 0 {
			missingRequest += sample.request
		} else {
			missingRequest += averageRequest
		}
	}
	totalPods := float64(len(part.included) + len(part.missing))

	var desired int32
	if ratio > 1 {
		// Scale-up: missing pods contribute 0 usage but still consume capacity
		// (their requests stay in the denominator), so a missing pod cannot
		// manufacture load and the desired count stays conservative.
		effectiveRequests := requests + missingRequest
		effectiveRatio := (usage / effectiveRequests) / targetFraction
		desired = ceilToInt32(effectiveRatio * totalPods)
		if desired < currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale up"
	} else {
		// Scale-down: missing pods are charged 100% utilization (their full
		// request), which keeps the aggregate average high and prevents a
		// premature scale-down. The multiplier is the number of existing pods
		// from the pod list, so young pods that are excluded from the metric
		// still guard against over-shrinking while terminating pods do not.
		effectiveUsage := usage + missingRequest
		effectiveRequests := requests + missingRequest
		effectiveRatio := (effectiveUsage / effectiveRequests) / targetFraction
		desired = ceilToInt32(effectiveRatio * scaleDownBase(part))
		if desired > currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale down"
	}
	rec.DesiredReplicas = desired
	return rec, nil
}

func calculateAverageMetric(currentReplicas int32, pods []Pod, metric Metric, now time.Time, opts Options, coldCPU bool) (MetricRecommendation, error) {
	target := metric.Spec.TargetAverageValue
	part := partitionPods(pods, metric.PodValues, metric.Requests, now, opts, false, coldCPU)

	rec := MetricRecommendation{
		Spec:            metric.Spec,
		DesiredReplicas: currentReplicas,
		TargetValue:     target,
		IncludedPods:    len(part.included),
		MissingPods:     len(part.missing),
		IgnoredPods:     part.ignored + part.young,
	}
	if len(part.included) == 0 {
		rec.Reason = "no ready pods with usable metrics"
		return rec, nil
	}

	var sum float64
	for _, sample := range part.included {
		sum += sample.value
	}
	observed := sum / float64(len(part.included))
	ratio := observed / target
	rec.CurrentValue = observed
	rec.Ratio = ratio

	if math.IsNaN(ratio) {
		rec.Reason = "metric ratio is not a number"
		return rec, nil
	}
	if withinTolerance(ratio, opts.Tolerance) {
		rec.WithinTolerance = true
		rec.Reason = "ratio within tolerance"
		return rec, nil
	}

	var desired int32
	if ratio > 1 {
		// Missing pods contribute zero, so only the observed total drives the
		// scale-up.
		desired = ceilToInt32(sum / target)
		if desired < currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale up"
	} else {
		// Missing pods are assumed to sit exactly at the target. They each add
		// one replica worth of demand, which prevents them from being scaled
		// away based on no evidence. The recommendation is scaled by the number
		// of existing pods so young pods excluded from the metric still count
		// as existing replicas for scale-down safety.
		considered := len(part.included) + len(part.missing)
		effectiveSum := sum + float64(len(part.missing))*target
		effectiveAverage := effectiveSum / float64(considered)
		effectiveRatio := effectiveAverage / target
		desired = ceilToInt32(effectiveRatio * scaleDownBase(part))
		if desired > currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale down"
	}
	rec.DesiredReplicas = desired
	return rec, nil
}

func calculateScalarMetric(currentReplicas int32, metric Metric, opts Options) (MetricRecommendation, error) {
	rec := MetricRecommendation{
		Spec:            metric.Spec,
		DesiredReplicas: currentReplicas,
	}

	var ratio float64
	var desired int32

	switch metric.Spec.TargetType {
	case ValueTarget:
		target := metric.Spec.TargetValue
		ratio = metric.Value / target
		rec.CurrentValue = metric.Value
		rec.TargetValue = target
		switch {
		case currentReplicas > 0:
			desired = ceilToInt32(ratio * float64(currentReplicas))
		case metric.Value > 0:
			// Object/External values are not per-pod, so there is no intrinsic
			// "one replica" quantity to derive at zero. Advance by one to let
			// subsequent cycles converge.
			desired = 1
		default:
			desired = 0
		}
	case AverageValueTarget:
		target := metric.Spec.TargetAverageValue
		rec.TargetValue = target
		if currentReplicas > 0 {
			perPod := metric.Value / float64(currentReplicas)
			rec.CurrentValue = perPod
			ratio = perPod / target
		} else if metric.Value > 0 {
			rec.CurrentValue = metric.Value
			ratio = math.Inf(1)
		} else {
			rec.CurrentValue = 0
			ratio = 0
		}
		desired = ceilToInt32(metric.Value / target)
	default:
		return rec, fmt.Errorf("%w: unsupported scalar target type %q", ErrInvalidMetric, metric.Spec.TargetType)
	}

	rec.Ratio = ratio
	if math.IsNaN(ratio) {
		rec.Reason = "metric ratio is not a number"
		return rec, nil
	}
	if withinTolerance(ratio, opts.Tolerance) {
		rec.WithinTolerance = true
		rec.Reason = "ratio within tolerance"
		return rec, nil
	}

	if ratio > 1 {
		if desired < currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale up"
	} else {
		if desired > currentReplicas {
			desired = currentReplicas
		}
		rec.Reason = "scale down"
	}
	rec.DesiredReplicas = desired
	return rec, nil
}

func withinTolerance(ratio, tolerance float64) bool {
	if math.IsNaN(ratio) {
		return false
	}
	return math.Abs(ratio-1) <= tolerance
}

// scaleDownBase returns the number of pods that still exist for a scale-down
// decision: ready pods with observations, pods with missing observations, and
// young pods still inside InitialReadinessDelay. Terminating/finished pods are
// excluded because they are on their way out. Deriving the base from the pod
// list (rather than from currentReplicas) is safe whether the caller's current
// count already excludes terminating pods or not.
func scaleDownBase(part podPartition) float64 {
	return float64(len(part.included) + len(part.missing) + part.young)
}

func isCPUResource(spec MetricSpec) bool {
	return spec.Type == ResourceMetric && strings.EqualFold(spec.Name, "cpu")
}
