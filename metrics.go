package hpa

import (
	"fmt"
	"math"
	"strings"
	"time"
)

// MetricOptions controls a standalone metric calculation.
type MetricOptions struct {
	// Tolerance defaults to 0.1 when zero. ToleranceOverride can be used to
	// select an explicit value, including zero.
	Tolerance         float64
	ToleranceOverride *float64

	// Zero values select the Kubernetes controller defaults.
	CPUInitializationPeriod time.Duration
	InitialReadinessDelay   time.Duration

	// Now is the observation time. If zero, time.Now is used.
	Now    time.Time
	nowSet bool
}

type resolvedMetricOptions struct {
	tolerance      float64
	cpuInitPeriod  time.Duration
	readinessDelay time.Duration
	now            time.Time
}

func resolveMetricOptions(options MetricOptions) resolvedMetricOptions {
	tolerance := options.Tolerance
	if options.ToleranceOverride != nil {
		tolerance = *options.ToleranceOverride
	} else if tolerance <= 0 || math.IsNaN(tolerance) || math.IsInf(tolerance, 0) {
		tolerance = DefaultTolerance
	}
	if tolerance < 0 || math.IsNaN(tolerance) || math.IsInf(tolerance, 0) {
		tolerance = 0
	}

	cpuInitPeriod := options.CPUInitializationPeriod
	if cpuInitPeriod <= 0 {
		cpuInitPeriod = DefaultCPUInitializationPeriod
	}
	readinessDelay := options.InitialReadinessDelay
	if readinessDelay <= 0 {
		readinessDelay = DefaultInitialReadinessDelay
	}
	now := options.Now
	if !options.nowSet && now.IsZero() {
		now = time.Now()
	}

	return resolvedMetricOptions{
		tolerance:      tolerance,
		cpuInitPeriod:  cpuInitPeriod,
		readinessDelay: readinessDelay,
		now:            now,
	}
}

type classifiedPod struct {
	ignored        bool
	effectiveReady bool
	initializing   bool
	unready        bool
	hasMetric      bool
	value          float64
	hasRequest     bool
	request        float64
}

// CalculateMetricReplicas computes one metric's independent replica
// recommendation.
//
// For Resource and Pods metrics, only effective Ready pods contribute to the
// initial ratio. Pods that are not ready, are still in a controller grace
// period, or only have a metric older than their ReadyTime are set aside.
// Set-aside pods are assumed to use zero on a scale-up and at least their
// target load on a scale-down. This asymmetry prevents both premature scale-up
// from cold-start samples and premature scale-down from inactive pods.
func CalculateMetricReplicas(reading MetricReading, pods []PodState, currentReplicas int32, options MetricOptions) (MetricResult, error) {
	if currentReplicas < 0 {
		return MetricResult{}, fmt.Errorf("hpa: current replicas must not be negative")
	}
	if err := ValidateMetricSpec(reading.Spec); err != nil {
		return MetricResult{}, err
	}

	resolved := resolveMetricOptions(options)
	spec := reading.Spec
	metricType := normalizeMetricType(spec.Type)
	targetType := normalizeTargetType(spec.Target.Type)

	result := MetricResult{
		Spec:            spec,
		TargetValue:     spec.Target.Value,
		DesiredReplicas: currentReplicas,
	}

	switch metricType {
	case MetricExternal:
		return calculateExternalMetric(reading, pods, currentReplicas, resolved, result)
	case MetricResource, MetricPods:
		return calculatePerPodMetric(reading, pods, currentReplicas, resolved, result, metricType, targetType)
	default:
		return MetricResult{}, fmt.Errorf("hpa: unsupported metric type %q", spec.Type)
	}
}

func calculatePerPodMetric(
	reading MetricReading,
	pods []PodState,
	currentReplicas int32,
	options resolvedMetricOptions,
	result MetricResult,
	metricType MetricType,
	targetType MetricTargetType,
) (MetricResult, error) {
	classes := classifyPods(pods, reading.Spec, options)

	var knownReady []classifiedPod
	var all []classifiedPod
	hasSetAside := false

	for i := range classes {
		class := classes[i]
		if class.ignored {
			result.IgnoredPods++
			continue
		}
		all = append(all, class)

		if class.initializing {
			result.InitializingPods++
		} else if class.unready {
			result.UnreadyPods++
		}
		if class.effectiveReady {
			result.ReadyPods++
		}

		if metricType == MetricResource && targetType == UtilizationTarget &&
			(!class.hasRequest || class.request <= 0) {
			result.Missing = true
			result.Reason = "resource request is missing or zero"
			return result, nil
		}

		usable := class.hasMetric && metricValueValid(class.value)
		if metricType == MetricResource && targetType == UtilizationTarget {
			usable = usable && class.hasRequest && class.request > 0
		}
		if !usable {
			result.MissingPods++
		}

		if class.effectiveReady && usable {
			knownReady = append(knownReady, class)
		} else if !class.effectiveReady || !usable {
			hasSetAside = true
		}
	}

	if len(knownReady) == 0 {
		result.Missing = true
		result.Reason = "no usable metrics from ready pods"
		return result, nil
	}

	var currentValue float64
	if metricType == MetricResource && targetType == UtilizationTarget {
		sumUsage := 0.0
		sumRequests := 0.0
		for _, class := range knownReady {
			sumUsage += class.value
			sumRequests += class.request
		}
		if sumRequests <= 0 {
			result.Missing = true
			result.Reason = "resource requests are zero for all ready pods"
			return result, nil
		}
		currentValue = math.Ceil(sumUsage * 100 / sumRequests)
	} else {
		sum := 0.0
		for _, class := range knownReady {
			sum += class.value
		}
		currentValue = sum / float64(len(knownReady))
	}

	result.CurrentValue = currentValue
	result.UsageRatio = currentValue / result.TargetValue

	if withinTolerance(result.UsageRatio, options.tolerance) {
		result.WithinTolerance = true
		result.DesiredReplicas = currentReplicas
		result.Reason = "usage ratio is within tolerance"
		return result, nil
	}

	if currentReplicas == 0 {
		result.DesiredReplicas = 0
		result.Reason = "current replicas is zero"
		return result, nil
	}

	if !hasSetAside {
		base := result.ReadyPods
		if base == 0 {
			base = currentReplicas
		}
		result.DesiredReplicas = ceilReplicas(result.UsageRatio * float64(base))
		result.Reason = "calculated from ready pods"
		return result, nil
	}

	fallbackRatio := fallbackUsageRatio(
		all,
		metricType,
		targetType,
		result.TargetValue,
		result.UsageRatio > 1,
	)

	if fallbackRatio < 0 {
		result.Missing = true
		result.Reason = "unable to calculate fallback ratio"
		return result, nil
	}
	if withinTolerance(fallbackRatio, options.tolerance) {
		result.WithinTolerance = true
		result.DesiredReplicas = currentReplicas
		result.Reason = "fallback usage ratio is within tolerance"
		return result, nil
	}

	desired := ceilReplicas(fallbackRatio * float64(currentReplicas))
	if result.UsageRatio > 1 && desired < currentReplicas {
		desired = currentReplicas
	}
	if result.UsageRatio < 1 && desired > currentReplicas {
		desired = currentReplicas
	}
	result.DesiredReplicas = desired
	result.Reason = "calculated with conservative fallback for unready or missing pods"
	return result, nil
}

func fallbackUsageRatio(
	all []classifiedPod,
	metricType MetricType,
	targetType MetricTargetType,
	targetValue float64,
	scalingUp bool,
) float64 {
	if metricType == MetricResource && targetType == UtilizationTarget {
		sumUsage := 0.0
		sumRequests := 0.0
		fallbackPercent := math.Max(100, targetValue)

		for _, class := range all {
			usable := class.hasMetric && metricValueValid(class.value)
			requestUsable := class.hasRequest && class.request > 0
			if !requestUsable {
				continue
			}

			sumRequests += class.request
			switch {
			case class.effectiveReady && usable:
				sumUsage += class.value
			case scalingUp:
				// Unready and missing pods are assumed to consume nothing.
			default:
				fallback := class.request * fallbackPercent / 100
				if usable && class.value > fallback {
					fallback = class.value
				}
				sumUsage += fallback
			}
		}

		if sumRequests <= 0 {
			return -1
		}
		utilization := math.Ceil(sumUsage * 100 / sumRequests)
		return utilization / targetValue
	}

	sum := 0.0
	count := 0
	for _, class := range all {
		count++
		usable := class.hasMetric && metricValueValid(class.value)
		switch {
		case class.effectiveReady && usable:
			sum += class.value
		case scalingUp:
			// Keep the zero fallback.
		default:
			fallback := targetValue
			if usable && class.value > fallback {
				fallback = class.value
			}
			sum += fallback
		}
	}

	if count == 0 {
		return -1
	}
	return (sum / float64(count)) / targetValue
}

func classifyPods(pods []PodState, spec MetricSpec, options resolvedMetricOptions) []classifiedPod {
	classes := make([]classifiedPod, 0, len(pods))
	isCPU := strings.EqualFold(spec.Name, "cpu")

	for i := range pods {
		pod := &pods[i]
		class := classifiedPod{}

		if pod.Deleting || pod.Phase == PhaseFailed || pod.Phase == PhaseSucceeded {
			class.ignored = true
			classes = append(classes, class)
			continue
		}

		ready := pod.Ready && pod.Phase != PhasePending
		startKnown := !pod.StartTime.IsZero()
		inCPUInit := isCPU && startKnown && options.now.Before(pod.StartTime.Add(options.cpuInitPeriod))
		inReadinessDelay := !ready && startKnown && options.now.Before(pod.StartTime.Add(options.readinessDelay))

		value, hasMetric := pod.Usage[spec.Name]
		if !hasMetric {
			value = 0
		}

		staleMetric := false
		if metricTime, ok := pod.MetricTime[spec.Name]; ok && !pod.ReadyTime.IsZero() {
			staleMetric = metricTime.Before(pod.ReadyTime)
		}

		setAside := !ready || inCPUInit || inReadinessDelay || staleMetric
		class.effectiveReady = !setAside
		class.initializing = setAside && (inCPUInit || inReadinessDelay)
		class.unready = setAside && !class.initializing
		class.hasMetric = hasMetric
		class.value = value

		if request, ok := pod.Requests[spec.Name]; ok {
			class.hasRequest = true
			class.request = request
		}

		classes = append(classes, class)
	}

	return classes
}

func calculateExternalMetric(
	reading MetricReading,
	pods []PodState,
	currentReplicas int32,
	options resolvedMetricOptions,
	result MetricResult,
) (MetricResult, error) {
	if len(reading.Values) == 0 {
		result.Missing = true
		result.Reason = "external metric has no values"
		return result, nil
	}

	total := 0.0
	for _, value := range reading.Values {
		if !metricValueValid(value) {
			result.Missing = true
			result.Reason = "external metric contains an invalid value"
			return result, nil
		}
		total += value
	}

	readyPods := countReadyPods(pods)
	result.ReadyPods = readyPods
	targetType := normalizeTargetType(reading.Spec.Target.Type)

	switch targetType {
	case ValueTarget:
		result.CurrentValue = total
		result.UsageRatio = total / result.TargetValue
	case AverageValueTarget:
		base := readyPods
		if base == 0 {
			base = currentReplicas
		}
		if base == 0 {
			result.CurrentValue = total
			result.UsageRatio = total / result.TargetValue
		} else {
			result.CurrentValue = total / float64(base)
			result.UsageRatio = result.CurrentValue / result.TargetValue
		}
	default:
		return MetricResult{}, fmt.Errorf("hpa: External metric %q supports Value or AverageValue targets", reading.Spec.Name)
	}

	if withinTolerance(result.UsageRatio, options.tolerance) {
		result.WithinTolerance = true
		result.DesiredReplicas = currentReplicas
		result.Reason = "usage ratio is within tolerance"
		return result, nil
	}

	result.DesiredReplicas = ceilReplicas(total / result.TargetValue)
	result.Reason = "calculated from external metric total"
	return result, nil
}

func countReadyPods(pods []PodState) int32 {
	var count int32
	for i := range pods {
		pod := &pods[i]
		if pod.Phase == PhaseFailed || pod.Phase == PhaseSucceeded {
			continue
		}
		if pod.Ready && pod.Phase != PhasePending {
			count++
		}
	}
	return count
}

func metricValueValid(value float64) bool {
	return value >= 0 && !math.IsNaN(value) && !math.IsInf(value, 0)
}

func withinTolerance(ratio, tolerance float64) bool {
	const epsilon = 1e-9
	return math.Abs(ratio-1) <= tolerance+epsilon
}

func ceilReplicas(value float64) int32 {
	if math.IsNaN(value) || value <= 0 {
		return 0
	}
	if value >= float64(math.MaxInt32) {
		return math.MaxInt32
	}
	return int32(math.Ceil(value))
}
