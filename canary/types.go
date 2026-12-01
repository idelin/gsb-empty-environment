// Package canary implements a dependency-free canary progressive-rollout
// controller with declarative stage tables, a deterministic traffic-weight
// state machine and automatic metric-based promotion/rollback decisions.
package canary

import (
	"errors"
	"sync"
	"time"
)

// State is a traffic-weight switching state-machine state.
type State int

const (
	Initializing State = iota
	Warming
	Analyzing
	Promoting
	Paused
	RollingBack
	Aborted
	Completed
)

// String returns the canonical upper-camel-case state name.
func (s State) String() string {
	switch s {
	case Initializing:
		return "Initializing"
	case Warming:
		return "Warming"
	case Analyzing:
		return "Analyzing"
	case Promoting:
		return "Promoting"
	case Paused:
		return "Paused"
	case RollingBack:
		return "RollingBack"
	case Aborted:
		return "Aborted"
	case Completed:
		return "Completed"
	default:
		return "Unknown"
	}
}

// Terminal reports whether the state is terminal.
func (s State) Terminal() bool {
	return s == Aborted || s == Completed
}

// Group identifies a controlled comparison cohort.
type Group int

const (
	Baseline Group = iota
	Canary
)

func (g Group) String() string {
	if g == Canary {
		return "canary"
	}
	return "baseline"
}

// MetricKind selects the statistical test applied to a metric.
type MetricKind int

const (
	// LatencyMetric compares two latency distributions with a one-sided
	// Mann-Whitney U test (exact when feasible, tie-corrected normal
	// approximation otherwise).
	LatencyMetric MetricKind = iota
	// ErrorRateMetric compares two error proportions with a one-sided
	// two-sample Z test by default, or an exact hypergeometric upper tail.
	ErrorRateMetric
	// CustomDistributionMetric behaves like LatencyMetric but is fed through
	// Sample.Custom instead of the built-in Latency field.
	CustomDistributionMetric
)

func (k MetricKind) String() string {
	switch k {
	case LatencyMetric:
		return "latency_mwu"
	case ErrorRateMetric:
		return "error_rate_z"
	case CustomDistributionMetric:
		return "custom_distribution_mwu"
	default:
		return "unknown"
	}
}

// SoftAction is taken when a soft metric fails SoftConsecutiveLimit windows.
type SoftAction int

const (
	// SoftPause parks the rollout in Paused for human intervention.
	SoftPause SoftAction = iota
	// SoftRollback rolls the canary back to zero weight.
	SoftRollback
)

func (a SoftAction) String() string {
	if a == SoftRollback {
		return "rollback"
	}
	return "pause"
}

// Stage is one declarative step of the rollout table.
type Stage struct {
	// Name is an optional human-readable label; the stage index is used
	// when it is empty.
	Name string
	// CanaryWeight is the traffic percentage (0..100) applied to canary.
	CanaryWeight int
	// Warmup is the quiet period after the weight switch during which
	// observations are recorded but never analyzed.
	Warmup time.Duration
	// MinObservation is the minimum total time spent in Analyzing for
	// the stage before a pass verdict is allowed.
	MinObservation time.Duration
	// MinSamples is the minimum number of samples required from each
	// cohort before a pass verdict is allowed.
	MinSamples int
}

// MetricSpec declares one judged metric.
type MetricSpec struct {
	// Name is the unique metric identifier. It must match Sample.Custom
	// keys for CustomDistributionMetric.
	Name string
	Kind MetricKind
	// Hard makes the metric a guardrail: a single failed window rolls
	// the canary back immediately and locks the controller.
	Hard bool
	// Alpha is the one-sided significance level (0 < alpha < 1).
	Alpha float64
	// Weight is used by the weighted composite verdict; it defaults to 1.
	Weight float64
	// SoftConsecutiveLimit is the number of consecutively failed windows
	// tolerated for a soft metric before SoftAction is taken (>= 1).
	SoftConsecutiveLimit int
	// SoftAction is taken once the consecutive limit is reached.
	SoftAction SoftAction
	// UseExact forces the exact test variant (hypergeometric upper tail
	// for error-rate metrics; exact Mann-Whitney enumeration for
	// distribution metrics when the sample size permits).
	UseExact bool
	// MaxEffect allows small, practically irrelevant degradations to pass:
	// a distribution metric only fails when the canary mean exceeds the
	// baseline mean by more than this absolute amount. Zero means the
	// statistical verdict alone decides.
	MaxEffect float64
}

// Config is the declarative rollout specification.
type Config struct {
	Stages []Stage
	// Metrics are judged at every analysis window.
	Metrics []MetricSpec
	// Window is the duration of one Analyzing observation window.
	Window time.Duration
	// MaxAnalyzeDuration bounds the total Analyzing time of one stage;
	// if sample requirements are still unmet the controller goes Paused.
	MaxAnalyzeDuration time.Duration
	// CompositePassWeight is the fraction of total soft-metric weight that
	// must pass within a window. Hard metrics are not part of the composite.
	// Zero defaults to 1.0 (every soft metric must pass).
	CompositePassWeight float64
	// CompositeConsecutiveLimit bounds consecutively failed composite
	// windows; defaults to 3.
	CompositeConsecutiveLimit int
	// CompositeAction is taken when the composite limit is reached.
	CompositeAction SoftAction
	// Clock injects time for deterministic testing; defaults to wall clock.
	Clock Clock
	// Applier receives every weight switch; defaults to a recording no-op.
	Applier WeightApplier
}

// Validate checks the specification and applies documented defaults.
func (c *Config) Validate() error {
	if len(c.Stages) == 0 {
		return errors.New("canary: at least one stage required")
	}
	for i, st := range c.Stages {
		if st.CanaryWeight < 0 || st.CanaryWeight > 100 {
			return errors.New("canary: stage weight out of [0,100]")
		}
		if i > 0 && st.CanaryWeight < c.Stages[i-1].CanaryWeight {
			return errors.New("canary: stage weights must be non-decreasing")
		}
		if st.Warmup < 0 || st.MinObservation < 0 || st.MinSamples < 0 {
			return errors.New("canary: negative stage duration or sample count")
		}
	}
	if len(c.Metrics) == 0 {
		return errors.New("canary: at least one metric required")
	}
	names := map[string]bool{}
	for i, m := range c.Metrics {
		if m.Name == "" {
			return errors.New("canary: metric name required")
		}
		if names[m.Name] {
			return errors.New("canary: duplicate metric name " + m.Name)
		}
		names[m.Name] = true
		if m.Alpha <= 0 || m.Alpha >= 1 {
			return errors.New("canary: metric alpha must be within (0,1)")
		}
		if !m.Hard {
			if m.SoftConsecutiveLimit <= 0 {
				return errors.New("canary: soft metric consecutive limit must be positive")
			}
		}
		_ = i
	}
	if c.Window <= 0 {
		return errors.New("canary: window duration must be positive")
	}
	if c.MaxAnalyzeDuration <= 0 {
		c.MaxAnalyzeDuration = c.Window * 10
	}
	if c.MaxAnalyzeDuration < c.Window {
		return errors.New("canary: max analyze duration must cover one window")
	}
	if c.CompositePassWeight == 0 {
		c.CompositePassWeight = 1
	}
	if c.CompositePassWeight < 0 || c.CompositePassWeight > 1 {
		return errors.New("canary: composite pass weight must be within (0,1]")
	}
	if c.CompositeConsecutiveLimit == 0 {
		c.CompositeConsecutiveLimit = 3
	}
	if c.Clock == nil {
		c.Clock = SystemClock{}
	}
	if c.Applier == nil {
		c.Applier = &NoopApplier{}
	}
	return nil
}

// Clock abstracts time acquisition so controllers are fully deterministic.
type Clock interface {
	Now() time.Time
}

// SystemClock reads the wall clock via time.Now.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time { return time.Now() }

// WeightApplier receives traffic-weight switches. Implementations must be
// safe for concurrent use.
type WeightApplier interface {
	ApplyWeight(canaryPercent int, stageIndex int, at time.Time) error
}

// NoopApplier records applied weights in memory and never fails.
type NoopApplier struct {
	mu      sync.Mutex
	History []WeightRecord
}

// WeightRecord is one applied weight switch.
type WeightRecord struct {
	CanaryPercent int
	StageIndex    int
	At            time.Time
}

// NewNoopApplier constructs a recording no-op applier.
func NewNoopApplier() *NoopApplier {
	return &NoopApplier{}
}

// ApplyWeight records the switch.
func (n *NoopApplier) ApplyWeight(canaryPercent int, stageIndex int, at time.Time) error {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.History = append(n.History, WeightRecord{canaryPercent, stageIndex, at})
	return nil
}
