package hpa

import (
	"errors"
	"fmt"
	"math"
	"time"
)

const (
	// DefaultTolerance is the relative dead band around ratio 1.0 that is used
	// when Options.Tolerance is left at zero.
	DefaultTolerance = 0.1

	// DefaultCPUInitializationPeriod matches the Kubernetes default used to
	// ignore CPU samples from freshly started pods.
	DefaultCPUInitializationPeriod = 5 * time.Minute

	// DefaultInitialReadinessDelay matches the Kubernetes default grace period
	// for pods that have not published a metric yet.
	DefaultInitialReadinessDelay = 30 * time.Second
)

var (
	// ErrInvalidConfig is returned when a Config, Behavior or policy is
	// internally inconsistent.
	ErrInvalidConfig = errors.New("hpa: invalid config")

	// ErrInvalidMetric is returned when a MetricSpec is not valid for its
	// metric type or is missing its target.
	ErrInvalidMetric = errors.New("hpa: invalid metric")
)

// MetricType enumerates the four autoscaling/v2 metric sources.
type MetricType string

const (
	// ResourceMetric is a per-pod resource metric such as CPU or memory.
	ResourceMetric MetricType = "Resource"

	// PodsMetric is a custom per-pod metric.
	PodsMetric MetricType = "Pods"

	// ObjectMetric is a metric attached to another object in the cluster.
	ObjectMetric MetricType = "Object"

	// ExternalMetric is a metric not attached to a Kubernetes object.
	ExternalMetric MetricType = "External"
)

// TargetType enumerates the ways a metric target can be expressed.
type TargetType string

const (
	// UtilizationTarget is a percentage of the container resource request.
	UtilizationTarget TargetType = "Utilization"

	// AverageValueTarget is an absolute value averaged over ready pods.
	AverageValueTarget TargetType = "AverageValue"

	// ValueTarget is an absolute value for a single object.
	ValueTarget TargetType = "Value"
)

// MetricSpec describes one metric and its target. Name is the resource name
// for Resource metrics (for example "cpu") and the metric name otherwise.
type MetricSpec struct {
	Type               MetricType
	Name               string
	TargetType         TargetType
	TargetUtilization  int32
	TargetAverageValue float64
	TargetValue        float64
}

// ResourceUtilization targets a percentage of the resource request.
func ResourceUtilization(name string, targetPercent int32) MetricSpec {
	return MetricSpec{
		Type:              ResourceMetric,
		Name:              name,
		TargetType:        UtilizationTarget,
		TargetUtilization: targetPercent,
	}
}

// ResourceAverageValue targets an absolute average resource usage per pod.
func ResourceAverageValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:               ResourceMetric,
		Name:               name,
		TargetType:         AverageValueTarget,
		TargetAverageValue: target,
	}
}

// PodsAverageValue targets an absolute average custom metric value per pod.
func PodsAverageValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:               PodsMetric,
		Name:               name,
		TargetType:         AverageValueTarget,
		TargetAverageValue: target,
	}
}

// ObjectValue targets an absolute value of an object metric.
func ObjectValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:        ObjectMetric,
		Name:        name,
		TargetType:  ValueTarget,
		TargetValue: target,
	}
}

// ObjectAverageValue targets an object metric as an average per pod.
func ObjectAverageValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:               ObjectMetric,
		Name:               name,
		TargetType:         AverageValueTarget,
		TargetAverageValue: target,
	}
}

// ExternalValue targets an absolute value of an external metric.
func ExternalValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:        ExternalMetric,
		Name:        name,
		TargetType:  ValueTarget,
		TargetValue: target,
	}
}

// ExternalAverageValue targets an external metric as an average per pod.
func ExternalAverageValue(name string, target float64) MetricSpec {
	return MetricSpec{
		Type:               ExternalMetric,
		Name:               name,
		TargetType:         AverageValueTarget,
		TargetAverageValue: target,
	}
}

func (s MetricSpec) validate() error {
	if s.Name == "" {
		return fmt.Errorf("%w: metric name is required", ErrInvalidMetric)
	}
	switch s.Type {
	case ResourceMetric:
		switch s.TargetType {
		case UtilizationTarget:
			if s.TargetUtilization <= 0 {
				return fmt.Errorf("%w: resource %q utilization target must be > 0", ErrInvalidMetric, s.Name)
			}
		case AverageValueTarget:
			if !(s.TargetAverageValue > 0) {
				return fmt.Errorf("%w: resource %q average target must be > 0", ErrInvalidMetric, s.Name)
			}
		default:
			return fmt.Errorf("%w: resource %q must use Utilization or AverageValue target", ErrInvalidMetric, s.Name)
		}
	case PodsMetric:
		if s.TargetType != AverageValueTarget {
			return fmt.Errorf("%w: Pods metric %q must use AverageValue target", ErrInvalidMetric, s.Name)
		}
		if !(s.TargetAverageValue > 0) {
			return fmt.Errorf("%w: Pods metric %q average target must be > 0", ErrInvalidMetric, s.Name)
		}
	case ObjectMetric, ExternalMetric:
		switch s.TargetType {
		case ValueTarget:
			if !(s.TargetValue > 0) {
				return fmt.Errorf("%w: %s metric %q value target must be > 0", ErrInvalidMetric, s.Type, s.Name)
			}
		case AverageValueTarget:
			if !(s.TargetAverageValue > 0) {
				return fmt.Errorf("%w: %s metric %q average target must be > 0", ErrInvalidMetric, s.Type, s.Name)
			}
		default:
			return fmt.Errorf("%w: %s metric %q must use Value or AverageValue target", ErrInvalidMetric, s.Type, s.Name)
		}
	default:
		return fmt.Errorf("%w: unknown metric type %q", ErrInvalidMetric, s.Type)
	}
	return nil
}

// PodPhase mirrors the subset of core/v1 PodPhase that influences autoscaling.
type PodPhase string

const (
	PodRunning   PodPhase = "Running"
	PodPending   PodPhase = "Pending"
	PodSucceeded PodPhase = "Succeeded"
	PodFailed    PodPhase = "Failed"
	PodUnknown   PodPhase = "Unknown"
)

// Pod is the pod state needed by the replica calculator. An empty Phase with
// Ready=true is treated as a running ready pod, which keeps hand-built test
// fixtures concise.
type Pod struct {
	Name string

	Phase PodPhase
	Ready bool

	// StartTime is when the pod was created/started. The zero value means
	// "unknown", in which case neither CPUInitializationPeriod nor
	// InitialReadinessDelay applies.
	StartTime time.Time

	// DeletionTimestamp marks a pod that is terminating. Any non-nil value
	// causes the pod to be ignored.
	DeletionTimestamp *time.Time

	// MarkedForDeletion is an explicit deletion marker for control planes that
	// do not populate DeletionTimestamp.
	MarkedForDeletion bool
}

func (p Pod) isReady() bool {
	if p.Phase == PodPending || p.Phase == PodSucceeded || p.Phase == PodFailed {
		return false
	}
	return p.Ready
}

func (p Pod) isDeleting() bool {
	return p.MarkedForDeletion || p.DeletionTimestamp != nil
}

func (p Pod) startedWithin(now time.Time, window time.Duration) bool {
	if window <= 0 || p.StartTime.IsZero() {
		return false
	}
	return now.Sub(p.StartTime) < window
}

// Metric is one observed metric sample. PodValues is used by Resource and Pods
// metrics; Requests is used by Resource/Utilization. Value is used by Object
// and External metrics.
//
// A pod missing from PodValues is treated as a pod without an observation,
// not as a zero sample. A zero (or negative) request is also treated as an
// unavailable observation for utilization metrics.
type Metric struct {
	Spec      MetricSpec
	PodValues map[string]float64
	Requests  map[string]float64
	Value     float64
}

// Options controls the debouncing and cold-start behaviour of the calculator.
type Options struct {
	// Tolerance is the relative dead band around ratio 1.0. Zero selects
	// DefaultTolerance; a negative value disables the dead band.
	Tolerance float64

	// CPUInitializationPeriod ignores CPU samples from pods that started less
	// than this duration ago. Zero disables the check.
	CPUInitializationPeriod time.Duration

	// InitialReadinessDelay ignores pods that have no metric yet when they
	// started less than this duration ago. Zero disables the check.
	InitialReadinessDelay time.Duration
}

// DefaultOptions returns Kubernetes-like defaults. The delay values are only
// applied when this helper is used; the zero Options value disables them.
func DefaultOptions() Options {
	return Options{
		Tolerance:               DefaultTolerance,
		CPUInitializationPeriod: DefaultCPUInitializationPeriod,
		InitialReadinessDelay:   DefaultInitialReadinessDelay,
	}
}

func (o Options) normalized() Options {
	if math.IsNaN(o.Tolerance) {
		o.Tolerance = DefaultTolerance
	}
	if o.Tolerance == 0 {
		o.Tolerance = DefaultTolerance
	}
	if o.Tolerance < 0 {
		o.Tolerance = 0
	}
	if o.CPUInitializationPeriod < 0 {
		o.CPUInitializationPeriod = 0
	}
	if o.InitialReadinessDelay < 0 {
		o.InitialReadinessDelay = 0
	}
	return o
}

// ScaleEvent records one completed scaling action. Delta is
// ToReplicas - FromReplicas (positive for scale-up, negative for scale-down).
type ScaleEvent struct {
	Time         time.Time
	FromReplicas int32
	ToReplicas   int32
}

// Delta returns the signed replica change of the event.
func (e ScaleEvent) Delta() int32 {
	return e.ToReplicas - e.FromReplicas
}

// Config is the immutable configuration of an Engine.
type Config struct {
	MinReplicas int32
	MaxReplicas int32
	Options

	// Behavior is the scale-up/scale-down behaviour. nil selects
	// DefaultBehavior. A non-nil zero value disables stabilization windows and
	// policies.
	Behavior *Behavior

	// InitialEvents seeds the historical event ledger. Use this when the
	// control plane restarts and must respect scaling that already happened.
	InitialEvents []ScaleEvent
}

// DefaultConfig returns a config with Kubernetes-like options. Behavior is
// left nil, which selects DefaultBehavior.
func DefaultConfig(minReplicas, maxReplicas int32) Config {
	return Config{
		MinReplicas: minReplicas,
		MaxReplicas: maxReplicas,
		Options:     DefaultOptions(),
	}
}

func (c Config) normalize() (Config, error) {
	if c.MinReplicas < 0 {
		return c, fmt.Errorf("%w: MinReplicas must be >= 0", ErrInvalidConfig)
	}
	if c.MaxReplicas <= 0 {
		return c, fmt.Errorf("%w: MaxReplicas must be > 0", ErrInvalidConfig)
	}
	if c.MaxReplicas < c.MinReplicas {
		return c, fmt.Errorf("%w: MaxReplicas (%d) must be >= MinReplicas (%d)", ErrInvalidConfig, c.MaxReplicas, c.MinReplicas)
	}
	c.Options = c.Options.normalized()
	if c.Behavior != nil {
		behavior := *c.Behavior
		if err := behavior.normalize(); err != nil {
			return c, err
		}
		behavior = behavior.clone()
		c.Behavior = &behavior
	}
	for _, event := range c.InitialEvents {
		if event.FromReplicas < 0 || event.ToReplicas < 0 {
			return c, fmt.Errorf("%w: initial event replica counts must be >= 0", ErrInvalidConfig)
		}
	}
	c.InitialEvents = append([]ScaleEvent(nil), c.InitialEvents...)
	return c, nil
}

// Direction is the direction of a metric or final recommendation relative to
// the current replica count.
type Direction int

const (
	DirectionNone Direction = iota
	DirectionUp
	DirectionDown
)

func (d Direction) String() string {
	switch d {
	case DirectionUp:
		return "up"
	case DirectionDown:
		return "down"
	default:
		return "none"
	}
}

// MetricRecommendation is the result of evaluating a single metric.
type MetricRecommendation struct {
	Spec            MetricSpec
	DesiredReplicas int32

	// Ratio is the observed value divided by the target. A ratio greater than
	// one recommends scale-up.
	Ratio float64

	// CurrentValue/TargetValue are expressed in the metric's natural units
	// (a fraction for Utilization, an absolute per-pod value otherwise).
	CurrentValue float64
	TargetValue  float64

	WithinTolerance bool
	IncludedPods    int
	MissingPods     int
	// IgnoredPods counts pods excluded from the average: terminating, already
	// finished, or still too young to have published a metric.
	IgnoredPods int
	Reason      string
}

// MetricsResult is the max-reduced result of evaluating multiple metrics.
type MetricsResult struct {
	DesiredReplicas int32
	Recommendations []MetricRecommendation
}

// Request is one decision cycle.
type Request struct {
	// Now is the evaluation time. The zero value means time.Now().
	Now time.Time

	// CurrentReplicas is the current desired replica count of the workload.
	CurrentReplicas int32

	Pods    []Pod
	Metrics []Metric
}

// Decision is the outcome of one Engine.Decide call.
type Decision struct {
	Now                   time.Time
	CurrentReplicas       int32
	MetricDesiredReplicas int32
	StabilizedReplicas    int32
	DesiredReplicas       int32
	Direction             Direction
	PoliciesLimited       bool
	PoliciesDisabled      bool
	Reason                string
	Metrics               []MetricRecommendation
}

func clampInt32(v, lo, hi int32) int32 {
	if v < lo {
		return lo
	}
	if v > hi {
		return hi
	}
	return v
}

func ceilToInt32(v float64) int32 {
	switch {
	case math.IsNaN(v) || v <= 0:
		return 0
	case v >= math.MaxInt32:
		return math.MaxInt32
	default:
		return int32(math.Ceil(v))
	}
}

func floorToInt32(v float64) int32 {
	switch {
	case math.IsNaN(v) || v <= 0:
		return 0
	case v >= math.MaxInt32:
		return math.MaxInt32
	default:
		return int32(math.Floor(v))
	}
}
