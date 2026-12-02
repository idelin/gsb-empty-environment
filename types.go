package rca

import "time"

// ChangeKind classifies a node change event.
type ChangeKind string

const (
	// ChangeRelease denotes a deployment / release event.
	ChangeRelease ChangeKind = "release"
	// ChangeConfig denotes a configuration change event.
	ChangeConfig ChangeKind = "config"
)

// ChangeEvent is a recent release or configuration change affecting a node.
type ChangeEvent struct {
	// Time is when the change was applied.
	Time time.Time
	// Kind is ChangeRelease or ChangeConfig.
	Kind ChangeKind
	// Description is an optional human-readable summary.
	Description string
}

// Node is a service / component in the directed call dependency graph.
type Node struct {
	// ID is the globally unique, stable node identifier.
	ID string
	// ErrorRate is the observed error ratio in the analysis window, in [0,1].
	ErrorRate float64
	// P99Deviation is the relative P99 latency deviation from baseline,
	// e.g. 0.35 means +35%, 1.0 means +100%.
	P99Deviation float64
	// Saturation is the resource / pool saturation ratio in [0,1].
	Saturation float64
	// AnomalyAt is the first anomaly / alert timestamp for the node.
	// A zero value means the timestamp is unknown.
	AnomalyAt time.Time
	// Changes are recent release / config events for the node.
	Changes []ChangeEvent
}

// Edge is a directed call dependency: Caller invokes Callee.
type Edge struct {
	// Caller is the upstream invoking node ID.
	Caller string
	// Callee is the downstream dependency node ID.
	Callee string
	// Traffic is the relative call volume / edge weight. Values <= 0
	// are treated as 1.
	Traffic float64
	// RetryFactor is the retry / amplification multiplier (>= 1),
	// e.g. 3 means each call is retried up to three extra times on average.
	// Values <= 0 are treated as 1.
	RetryFactor float64
}

// Graph is the timestamped directed call dependency graph fed to Analyze.
type Graph struct {
	Nodes []Node
	Edges []Edge
}

// Config tunes the attribution pipeline. The zero value is replaced by
// DefaultConfig inside Analyze, so callers can start from DefaultConfig and
// override only the fields they need.
type Config struct {
	// TopK is the number of ranked root causes returned in Result.Ranked.
	// Non-positive values default to DefaultTopK. Result.All always contains
	// the full deterministic ordering of anomalous nodes.
	TopK int

	// Now is the reference analysis time used when a node has no anomaly
	// timestamp. The change decay is otherwise anchored at each node's
	// AnomalyAt. A zero value uses time.Now.
	Now time.Time

	// ChangeWindow is the maximum age of a change that still contributes a
	// prior. Changes older than the window get zero prior.
	ChangeWindow time.Duration
	// ChangeHalfLife is the exponential decay half-life of the change prior
	// inside ChangeWindow.
	ChangeHalfLife time.Duration

	// Weights of the four additive score components; they are normalised by
	// their sum internally. Defaults: Walk 0.30, Intrinsic 0.35,
	// Change 0.20, Time 0.15.
	WalkWeight      float64
	IntrinsicWeight float64
	ChangeWeight    float64
	TimeWeight      float64

	// RestartProb is the random-walk restart probability (RWR).
	RestartProb float64
	// MaxWalkSteps caps iterative walk / belief-propagation steps. The cap
	// guarantees termination even on arbitrary cyclic graphs.
	MaxWalkSteps int
	// ConvergenceEps is the max-abs score delta used for early stop.
	ConvergenceEps float64

	// TimeTolerance is clock-skew grace for the causal timestamp filter.
	TimeTolerance time.Duration
	// TimeScale controls the exponential causal-ordering score decay with
	// respect to the earliest anomaly onset.
	TimeScale time.Duration

	// Signal ramp thresholds: a component is 0 at or below Warn and 1 at or
	// above Crit, linearly interpolated between.
	ErrorWarn      float64
	ErrorCrit      float64
	LatencyWarn    float64
	LatencyCrit    float64
	SaturationWarn float64
	SaturationCrit float64

	// PenaltyStrength scales the pure-propagation penalty in [0,1].
	// Penalty factor = 1 - PenaltyStrength * explainFraction * (1 -
	// max(latencyComponent, saturationComponent)).
	PenaltyStrength float64
	// PureExplainThreshold is the explain-fraction at/above which a node can
	// be classified as a pure propagation intermediate.
	PureExplainThreshold float64
	// PureIntrinsicThreshold is the own latency/saturation component at/below
	// which a node counts as having no own latency/saturation anomaly.
	PureIntrinsicThreshold float64
}

// Default tuning constants.
const (
	DefaultTopK                   = 10
	DefaultChangeWindow           = 30 * time.Minute
	DefaultChangeHalfLife         = 10 * time.Minute
	DefaultWalkWeight             = 0.30
	DefaultIntrinsicWeight        = 0.35
	DefaultChangeWeight           = 0.20
	DefaultTimeWeight             = 0.15
	DefaultRestartProb            = 0.15
	DefaultMaxWalkSteps           = 256
	DefaultConvergenceEps         = 1e-12
	DefaultTimeScale              = 5 * time.Minute
	DefaultErrorWarn              = 0.05
	DefaultErrorCrit              = 0.40
	DefaultLatencyWarn            = 0.20
	DefaultLatencyCrit            = 1.00
	DefaultSaturationWarn         = 0.70
	DefaultSaturationCrit         = 0.95
	DefaultPenaltyStrength        = 0.85
	DefaultPureExplainThreshold   = 0.75
	DefaultPureIntrinsicThreshold = 0.15
)

// DefaultConfig returns the recommended tuning configuration.
func DefaultConfig() Config {
	return Config{
		TopK:                   DefaultTopK,
		ChangeWindow:           DefaultChangeWindow,
		ChangeHalfLife:         DefaultChangeHalfLife,
		WalkWeight:             DefaultWalkWeight,
		IntrinsicWeight:        DefaultIntrinsicWeight,
		ChangeWeight:           DefaultChangeWeight,
		TimeWeight:             DefaultTimeWeight,
		RestartProb:            DefaultRestartProb,
		MaxWalkSteps:           DefaultMaxWalkSteps,
		ConvergenceEps:         DefaultConvergenceEps,
		TimeScale:              DefaultTimeScale,
		ErrorWarn:              DefaultErrorWarn,
		ErrorCrit:              DefaultErrorCrit,
		LatencyWarn:            DefaultLatencyWarn,
		LatencyCrit:            DefaultLatencyCrit,
		SaturationWarn:         DefaultSaturationWarn,
		SaturationCrit:         DefaultSaturationCrit,
		PenaltyStrength:        DefaultPenaltyStrength,
		PureExplainThreshold:   DefaultPureExplainThreshold,
		PureIntrinsicThreshold: DefaultPureIntrinsicThreshold,
	}
}

// withDefaults returns c with every zero-valued tuning field filled from
// DefaultConfig.
func (c Config) withDefaults() Config {
	d := DefaultConfig()
	if c.TopK <= 0 {
		c.TopK = d.TopK
	}
	if c.ChangeWindow <= 0 {
		c.ChangeWindow = d.ChangeWindow
	}
	if c.ChangeHalfLife <= 0 {
		c.ChangeHalfLife = d.ChangeHalfLife
	}
	if c.WalkWeight == 0 && c.IntrinsicWeight == 0 && c.ChangeWeight == 0 && c.TimeWeight == 0 {
		c.WalkWeight, c.IntrinsicWeight, c.ChangeWeight, c.TimeWeight =
			d.WalkWeight, d.IntrinsicWeight, d.ChangeWeight, d.TimeWeight
	}
	if c.RestartProb <= 0 || c.RestartProb >= 1 {
		c.RestartProb = d.RestartProb
	}
	if c.MaxWalkSteps <= 0 {
		c.MaxWalkSteps = d.MaxWalkSteps
	}
	if c.ConvergenceEps <= 0 {
		c.ConvergenceEps = d.ConvergenceEps
	}
	if c.TimeScale <= 0 {
		c.TimeScale = d.TimeScale
	}
	if c.ErrorWarn == 0 && c.ErrorCrit == 0 {
		c.ErrorWarn, c.ErrorCrit = d.ErrorWarn, d.ErrorCrit
	}
	if c.ErrorCrit <= c.ErrorWarn {
		c.ErrorWarn, c.ErrorCrit = d.ErrorWarn, d.ErrorCrit
	}
	if c.LatencyWarn == 0 && c.LatencyCrit == 0 {
		c.LatencyWarn, c.LatencyCrit = d.LatencyWarn, d.LatencyCrit
	}
	if c.LatencyCrit <= c.LatencyWarn {
		c.LatencyWarn, c.LatencyCrit = d.LatencyWarn, d.LatencyCrit
	}
	if c.SaturationWarn == 0 && c.SaturationCrit == 0 {
		c.SaturationWarn, c.SaturationCrit = d.SaturationWarn, d.SaturationCrit
	}
	if c.SaturationCrit <= c.SaturationWarn {
		c.SaturationWarn, c.SaturationCrit = d.SaturationWarn, d.SaturationCrit
	}
	if c.PenaltyStrength <= 0 {
		c.PenaltyStrength = d.PenaltyStrength
	}
	if c.PureExplainThreshold <= 0 {
		c.PureExplainThreshold = d.PureExplainThreshold
	}
	if c.PureIntrinsicThreshold <= 0 {
		c.PureIntrinsicThreshold = d.PureIntrinsicThreshold
	}
	return c
}
