// Package hpa implements a deterministic Kubernetes HorizontalPodAutoscaler
// (autoscaling/v2) decision engine.
//
// The package has no dependencies outside the Go standard library. Callers
// provide a metric observation and the current pod state; the engine returns a
// replica recommendation after readiness handling, tolerance gating, metric
// arbitration, stabilization, rate limiting, and min/max clamping.
package hpa

import (
	"errors"
	"fmt"
	"math"
	"time"
)

const (
	// DefaultTolerance is the Kubernetes HPA v2 default metric tolerance.
	DefaultTolerance = 0.1

	// DefaultScaleDownStabilization is the Kubernetes HPA v2 default scale-down
	// stabilization window.
	DefaultScaleDownStabilization = 300 * time.Second

	// DefaultCPUInitializationPeriod is the default controller CPU
	// initialization period.
	DefaultCPUInitializationPeriod = 5 * time.Minute

	// DefaultInitialReadinessDelay is the default controller delay before an
	// unready pod is considered for its observed metric value.
	DefaultInitialReadinessDelay = 30 * time.Second
)

// MetricType identifies the HPA metric source.
type MetricType string

const (
	MetricResource MetricType = "Resource"
	MetricPods     MetricType = "Pods"
	MetricExternal MetricType = "External"
)

// MetricTargetType identifies how a metric target is expressed.
type MetricTargetType string

const (
	// UtilizationTarget is a percentage of the pod resource request.
	UtilizationTarget MetricTargetType = "Utilization"
	// AverageValueTarget is the desired average value per pod.
	AverageValueTarget MetricTargetType = "AverageValue"
	// ValueTarget is a desired absolute metric value.
	ValueTarget MetricTargetType = "Value"
)

// Target describes the desired value of a metric.
type Target struct {
	Type  MetricTargetType
	Value float64
}

// MetricSpec is the HPA-facing description of one metric.
type MetricSpec struct {
	Name   string
	Type   MetricType
	Target Target
}

// ResourceUtilization returns a Resource utilization metric spec. The target
// is a percentage, for example 60 for 60% of requests.
func ResourceUtilization(name string, target float64) MetricSpec {
	return MetricSpec{
		Name:   name,
		Type:   MetricResource,
		Target: Target{Type: UtilizationTarget, Value: target},
	}
}

// ResourceAverage returns a Resource average-value metric spec.
func ResourceAverage(name string, target float64) MetricSpec {
	return MetricSpec{
		Name:   name,
		Type:   MetricResource,
		Target: Target{Type: AverageValueTarget, Value: target},
	}
}

// PodsAverage returns a Pods average-value metric spec.
func PodsAverage(name string, target float64) MetricSpec {
	return MetricSpec{
		Name:   name,
		Type:   MetricPods,
		Target: Target{Type: AverageValueTarget, Value: target},
	}
}

// ExternalValue returns an External absolute-value metric spec.
func ExternalValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Name:   name,
		Type:   MetricExternal,
		Target: Target{Type: ValueTarget, Value: target},
	}
}

// ExternalAverage returns an External average-value metric spec.
func ExternalAverage(name string, target float64) MetricSpec {
	return MetricSpec{
		Name:   name,
		Type:   MetricExternal,
		Target: Target{Type: AverageValueTarget, Value: target},
	}
}

// Phase is the lifecycle phase used by the readiness classifier.
type Phase string

const (
	PhasePending   Phase = "Pending"
	PhaseRunning   Phase = "Running"
	PhaseSucceeded Phase = "Succeeded"
	PhaseFailed    Phase = "Failed"
	PhaseUnknown   Phase = "Unknown"
)

// PodState is the subset of a pod and its metrics needed by the engine.
//
// Usage contains per-metric observations. For a Resource metric named "cpu",
// Requests must also contain "cpu". A metric that is absent from Usage is
// treated as missing rather than as a zero observation.
type PodState struct {
	Name string

	Phase     Phase
	Ready     bool
	Deleting  bool
	StartTime time.Time
	ReadyTime time.Time

	// Usage maps metric name to the latest observed value.
	Usage map[string]float64
	// Requests maps resource name to the pod's resource request.
	Requests map[string]float64
	// MetricTime optionally records when each metric observation was taken.
	// A sample older than ReadyTime is treated as stale for readiness purposes.
	MetricTime map[string]time.Time
}

// PodMetric is an alias retained for callers that use the Kubernetes term for
// per-pod metric state.
type PodMetric = PodState

// MetricReading is one metric observation supplied to a reconciliation.
//
// Resource and Pods readings obtain their per-pod values from PodState.Usage.
// External readings use Values. Multiple external values are reduced according
// to the target type: Value sums them and AverageValue averages them.
type MetricReading struct {
	Spec   MetricSpec
	Values []float64
}

// PolicyType is a Kubernetes HPA scaling policy type.
type PolicyType string

const (
	PodsPolicy    PolicyType = "Pods"
	PercentPolicy PolicyType = "Percent"

	// Kubernetes-style aliases.
	PodsScalingPolicy    = PodsPolicy
	PercentScalingPolicy = PercentPolicy
)

// ScalingPolicy limits how many replicas may change during PeriodSeconds.
type ScalingPolicy struct {
	Type          PolicyType
	Value         int32
	PeriodSeconds int32
}

// SelectPolicy chooses among multiple scaling policies. Max chooses the policy
// that allows the largest replica change; Min chooses the smallest change.
type SelectPolicy string

const (
	SelectMax      SelectPolicy = "Max"
	SelectMin      SelectPolicy = "Min"
	SelectDisabled SelectPolicy = "Disabled"

	// Kubernetes-style aliases.
	MaxChangePolicySelect = SelectMax
	MinChangePolicySelect = SelectMin
	DisabledPolicySelect  = SelectDisabled
)

// ScalingRules configures one scaling direction.
//
// A nil StabilizationWindowSeconds uses StabilizationWindow when non-zero. The
// scale-up default is zero; the scale-down default is 300 seconds. A non-nil
// pointer can be used to request an explicit zero window. An empty Policies
// slice leaves that direction unconstrained, apart from min/max clamping.
type ScalingRules struct {
	StabilizationWindow        time.Duration
	StabilizationWindowSeconds *int32
	Policies                   []ScalingPolicy
	SelectPolicy               SelectPolicy
}

// Config is the static HPA configuration.
type Config struct {
	MinReplicas int32
	MaxReplicas int32

	// Tolerance defaults to 0.1 when zero. ToleranceOverride can be used to
	// select an explicit value, including zero.
	Tolerance         float64
	ToleranceOverride *float64

	// CPUInitializationPeriod and InitialReadinessDelay default to the
	// Kubernetes controller defaults when zero. Pods without StartTime are not
	// penalized by these grace periods.
	CPUInitializationPeriod time.Duration
	InitialReadinessDelay   time.Duration

	ScaleUp   ScalingRules
	ScaleDown ScalingRules
}

// Input is one reconciliation observation.
type Input struct {
	CurrentReplicas int32
	Pods            []PodState
	Metrics         []MetricReading

	// Now optionally overrides the engine clock for this call.
	Now time.Time
}

// State is an alias for Input.
type State = Input

// Direction describes a scaling direction.
type Direction string

const (
	ScaleNone Direction = "None"
	ScaleUp   Direction = "Up"
	ScaleDown Direction = "Down"
)

// MetricResult is the per-metric replica recommendation and diagnostic data.
type MetricResult struct {
	Spec MetricSpec

	CurrentValue float64
	TargetValue  float64
	UsageRatio   float64

	DesiredReplicas  int32
	WithinTolerance  bool
	Missing          bool
	ReadyPods        int32
	UnreadyPods      int32
	InitializingPods int32
	MissingPods      int32
	IgnoredPods      int32
	Reason           string
}

// Decision is the result of one reconciliation.
type Decision struct {
	Now                       time.Time
	CurrentReplicas           int32
	RawRecommendation         int32
	StabilizedRecommendation  int32
	RateLimitedRecommendation int32
	DesiredReplicas           int32
	Direction                 Direction
	MissingMetrics            bool
	Metrics                   []MetricResult
	Reason                    string
}

// Recommendation is an entry in the stabilization history.
type Recommendation struct {
	At        time.Time
	Replicas  int32
	Direction Direction
}

// ScaleEvent is a completed replica change in the rate-limit history.
type ScaleEvent struct {
	At        time.Time
	Direction Direction
	Delta     int32
	From      int32
	To        int32
}

// Clock supplies the current time to an engine.
type Clock interface {
	Now() time.Time
}

type realClock struct{}

func (realClock) Now() time.Time { return time.Now() }

// Option customizes an Engine.
type Option func(*Engine)

// WithClock sets the engine clock.
func WithClock(clock Clock) Option {
	return func(engine *Engine) {
		if clock != nil {
			engine.clock = clock
		}
	}
}

func normalizeMetricType(metricType MetricType) MetricType {
	switch metricType {
	case MetricResource, MetricPods, MetricExternal:
		return metricType
	default:
		// Accept the lowercase spellings commonly used in configuration files.
		switch metricType {
		case "resource":
			return MetricResource
		case "pods":
			return MetricPods
		case "external":
			return MetricExternal
		default:
			return metricType
		}
	}
}

func normalizeTargetType(targetType MetricTargetType) MetricTargetType {
	switch targetType {
	case UtilizationTarget, AverageValueTarget, ValueTarget:
		return targetType
	default:
		switch targetType {
		case "utilization":
			return UtilizationTarget
		case "averagevalue", "averageValue":
			return AverageValueTarget
		case "value":
			return ValueTarget
		default:
			return targetType
		}
	}
}

// ValidateMetricSpec verifies that a metric source and target type are
// supported together.
func ValidateMetricSpec(spec MetricSpec) error {
	metricType := normalizeMetricType(spec.Type)
	targetType := normalizeTargetType(spec.Target.Type)

	if spec.Name == "" {
		return errors.New("hpa: metric name must not be empty")
	}
	if spec.Target.Value <= 0 || math.IsNaN(spec.Target.Value) || math.IsInf(spec.Target.Value, 0) {
		return fmt.Errorf("hpa: metric %q target must be greater than zero", spec.Name)
	}

	switch metricType {
	case MetricResource:
		if targetType != UtilizationTarget && targetType != AverageValueTarget {
			return fmt.Errorf("hpa: Resource metric %q supports Utilization or AverageValue targets", spec.Name)
		}
	case MetricPods:
		if targetType != AverageValueTarget {
			return fmt.Errorf("hpa: Pods metric %q supports only AverageValue targets", spec.Name)
		}
	case MetricExternal:
		if targetType != ValueTarget && targetType != AverageValueTarget {
			return fmt.Errorf("hpa: External metric %q supports Value or AverageValue targets", spec.Name)
		}
	default:
		return fmt.Errorf("hpa: unsupported metric type %q", spec.Type)
	}

	return nil
}
