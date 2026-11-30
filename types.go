// Package hpa provides a dependency-free implementation of the core
// HorizontalPodAutoscaler v2 decision pipeline.
//
// The package deliberately does not depend on k8s.io/api or client-go. Callers
// translate API objects into the small value types below and receive a replica
// decision from Autoscaler.Reconcile. The lower-level PodRatioCalculator,
// Stabilizer and RateLimiter types can also be used independently.
package hpa

import "time"

const (
	// DefaultTolerance is the default relative dead band around a metric ratio
	// of 1.0. A ratio within the band leaves the replica count unchanged.
	DefaultTolerance = 0.1

	// DefaultCPUInitializationPeriod matches the HPA controller's default
	// --horizontal-pod-autoscaler-cpu-initialization-period.
	DefaultCPUInitializationPeriod = 5 * time.Minute

	// DefaultInitialReadinessDelay matches the HPA controller's default
	// --horizontal-pod-autoscaler-initial-readiness-delay.
	DefaultInitialReadinessDelay = 30 * time.Second

	// DefaultScaleDownStabilizationWindow matches
	// --horizontal-pod-autoscaler-downscale-stabilization.
	DefaultScaleDownStabilizationWindow = 300 * time.Second
)

// ScaleDirection describes the direction of a proposed or applied change.
type ScaleDirection uint8

const (
	DirectionNone ScaleDirection = iota
	DirectionUp
	DirectionDown
)

func (d ScaleDirection) String() string {
	switch d {
	case DirectionUp:
		return "up"
	case DirectionDown:
		return "down"
	default:
		return "none"
	}
}

// PodClass is the classification HPA v2 assigns to a pod while evaluating a
// per-pod metric.
type PodClass uint8

const (
	PodReady PodClass = iota
	PodUnready
	PodMissing
	PodIgnored
)

func (c PodClass) String() string {
	switch c {
	case PodReady:
		return "Ready"
	case PodUnready:
		return "Unready"
	case PodMissing:
		return "Missing"
	case PodIgnored:
		return "Ignored"
	default:
		return "Unknown"
	}
}

// MetricType mirrors the autoscaling/v2 metric families. Resource and Pods
// metrics may be per-pod; Object and External metrics are aggregate values.
// The calculation itself only distinguishes whether per-pod observations were
// supplied.
type MetricType string

const (
	ResourceMetric MetricType = "Resource"
	PodsMetric     MetricType = "Pods"
	ObjectMetric   MetricType = "Object"
	ExternalMetric MetricType = "External"
)

// PodMetric is one pod's observation for a single metric.
//
// HasMetric distinguishes an observed zero from a missing sample. TargetUsage
// is optional; when zero, the metric-level TargetValue is used. Usage and
// TargetUsage must be expressed in the same unit as the metric target.
type PodMetric struct {
	Name        string
	Ready       bool
	StartTime   time.Time
	HasMetric   bool
	Usage       float64
	TargetUsage float64
	Ignore      bool
}

// MetricObservation is one configured HPA metric.
//
// For Resource and Pods metrics, Pods contains the per-pod samples and
// TargetValue is the average target (or the fallback per-pod target when a pod
// does not set TargetUsage). For Object and External metrics, CurrentValue and
// TargetValue are the aggregate current and desired values. When Pods is empty
// the aggregate form is used for every metric type. Set NoData when an
// aggregate metric could not be fetched.
type MetricObservation struct {
	Name         string
	Type         MetricType
	CurrentValue float64
	TargetValue  float64
	Pods         []PodMetric
	NoData       bool
}

// PodClassification retains the pod names in each HPA class.
type PodClassification struct {
	Ready   []string
	Unready []string
	Missing []string
	Ignored []string
}

// Count returns the number of pods in class.
func (c PodClassification) Count(class PodClass) int {
	switch class {
	case PodReady:
		return len(c.Ready)
	case PodUnready:
		return len(c.Unready)
	case PodMissing:
		return len(c.Missing)
	case PodIgnored:
		return len(c.Ignored)
	default:
		return 0
	}
}

// PodRatioConfig controls per-pod classification and tolerance. A zero
// Tolerance selects DefaultTolerance. Zero duration fields disable the
// corresponding startup exclusion; use the Default* constants to opt in to
// Kubernetes' defaults. A negative Tolerance disables the dead band.
type PodRatioConfig struct {
	Tolerance               float64
	CPUInitializationPeriod time.Duration
	InitialReadinessDelay   time.Duration
}

// PodRatioResult is the output of a per-pod metric evaluation.
type PodRatioResult struct {
	CurrentReplicas    int32
	DesiredReplicas    int32
	InitialUsageRatio  float64
	UsageRatio         float64
	WithinTolerance    bool
	MissingFallback    string
	ClassName          string
	Classifications    PodClassification
	ScaleUpWithUnready bool
}

// Count returns the number of pods in class.
func (r PodRatioResult) Count(class PodClass) int {
	return r.Classifications.Count(class)
}

// MetricProposal is the independent recommendation produced by one metric.
type MetricProposal struct {
	Name            string
	Type            MetricType
	DesiredReplicas int32
	Ratio           float64
	WithinTolerance bool
	NoData          bool
	Pods            PodClassification
}

// ScalingPolicyType is the autoscaling/v2 policy type.
type ScalingPolicyType string

const (
	PodsPolicy    ScalingPolicyType = "Pods"
	PercentPolicy ScalingPolicyType = "Percent"
)

// PolicySelect mirrors autoscaling/v2 SelectPolicy.
type PolicySelect string

const (
	MaxPolicy      PolicySelect = "Max"
	MinPolicy      PolicySelect = "Min"
	DisabledPolicy PolicySelect = "Disabled"
)

// ScalingPolicy is one rate limit. Percent values are relative to the replica
// count at the start of PeriodSeconds and are rounded up.
type ScalingPolicy struct {
	Type          ScalingPolicyType
	Value         int32
	PeriodSeconds int32
}

// ScalingRules configures one scaling direction. An empty Policies list uses
// the Kubernetes autoscaling/v2 defaults for that direction, unless
// SelectPolicy is Disabled.
type ScalingRules struct {
	Policies     []ScalingPolicy
	SelectPolicy PolicySelect
}

// ScaleEvent is an exact change that was applied to the scale target.
type ScaleEvent struct {
	At   time.Time
	From int32
	To   int32
}

// PolicyLimitDetail records how one rate policy derived its boundary.
type PolicyLimitDetail struct {
	Policy       ScalingPolicy
	BaseReplicas int32
	Allowance    int32
	Consumed     int32
	Remaining    int32
	AllowedLimit int32
}

// RateLimitResult is the aggregated bound for one scaling direction.
type RateLimitResult struct {
	Direction       ScaleDirection
	CurrentReplicas int32
	AllowedLimit    int32
	SelectPolicy    PolicySelect
	Disabled        bool
	Policies        []PolicyLimitDetail
}

// Recommendation is a timestamped raw recommendation retained by Stabilizer.
type Recommendation struct {
	At       time.Time
	Replicas int32
}

// AutoscalerConfig configures the complete HPA v2-style pipeline.
//
// A zero Tolerance selects DefaultTolerance. A zero CPUInitializationPeriod
// or InitialReadinessDelay selects the corresponding Kubernetes default; a
// negative value disables that check. ScaleDownStabilizationWindow == 0
// selects DefaultScaleDownStabilizationWindow; set
// DisableScaleDownStabilization to explicitly use no scale-down window. A
// negative stabilization window also disables that direction's window.
type AutoscalerConfig struct {
	MinReplicas                   int32
	MaxReplicas                   int32
	Tolerance                     float64
	CPUInitializationPeriod       time.Duration
	InitialReadinessDelay         time.Duration
	ScaleUpStabilizationWindow    time.Duration
	ScaleDownStabilizationWindow  time.Duration
	DisableScaleDownStabilization bool
	ScaleUpRules                  ScalingRules
	ScaleDownRules                ScalingRules
}

// Decision is the complete result of one reconcile pass.
type Decision struct {
	CurrentReplicas     int32
	RawRecommendation   int32
	StabilizedReplicas  int32
	RateLimitedReplicas int32
	FinalReplicas       int32
	Direction           ScaleDirection
	Proposals           []MetricProposal
	LimitedBy           string
}
