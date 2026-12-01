// Package bbrv2 implements the BBRv2 congestion control state machine
// (draft-cardwell-iccrg-bbr-congestion-control, "BBRv2") on top of an
// explicitly injected monotonic clock.
//
// The implementation is deliberately self-contained: it imports only the
// companion clock package and the Go standard library, uses integer
// arithmetic for every quantity that affects the control decision, and never
// observes wall-clock time. A single Controller instance is driven by the
// QUIC loss detector through the quic.CongestionController interface.
package bbrv2

import (
	"prescreen.local/ps-b942e73690/clock"
)

// State is one of the four top-level BBRv2 states.
type State int

const (
	Startup State = iota
	Drain
	ProbeBW
	ProbeRTT
)

// String renders the state name.
func (s State) String() string {
	switch s {
	case Startup:
		return "Startup"
	case Drain:
		return "Drain"
	case ProbeBW:
		return "ProbeBW"
	case ProbeRTT:
		return "ProbeRTT"
	default:
		return "Invalid"
	}
}

// ProbePhase is the ProbeBW sub-phase (BBRv2 "pacing gain cycle").
type ProbePhase int

const (
	// Cruise holds the queue steady: pacing gain 1.0, cwnd capped at inflight_hi.
	Cruise ProbePhase = iota
	// Refill refills the pipe to inflight_hi before probing upward.
	Refill
	// Up probes for more bandwidth, raising inflight up toward inflight_hi.
	Up
	// Down drains the queue created by the upward probe, capped at inflight_lo.
	Down
)

// String renders the sub-phase name.
func (p ProbePhase) String() string {
	switch p {
	case Cruise:
		return "Cruise"
	case Refill:
		return "Refill"
	case Up:
		return "Up"
	case Down:
		return "Down"
	default:
		return "Invalid"
	}
}

// Tunable thresholds (BBRv2 draft defaults; exposed for deterministic tests).
const (
	// startupGrowthTarget: BBRv2 exits Startup when delivery rate grows by
	// less than 25% per round for startupFullRounds consecutive rounds.
	startupGrowthTargetNum = 5
	startupGrowthTargetDen = 4
	startupFullRounds      = 3

	// lossExitThreshold: BBRv2 treats a round with >= 2% loss as a signal to
	// leave Startup and to bound inflight_hi in ProbeBW.
	lossExitThresholdNum = 2
	lossExitThresholdDen = 100

	// ecnAlpha: the tolerated ECN-CE fraction is 1/2 = 50% of the BBRv2
	// alpha=1/2 marking threshold; exceeding it shrinks inflight_hi/lo.
	ecnAlphaNum = 1
	ecnAlphaDen = 2

	// btlBwFilterLen is the BBRv2 max-bandwidth filter window in round trips.
	btlBwFilterLen = 10
	// minRTTFilterLen is the BBRv2 min_rtt window (10 s).
	minRTTFilterLen = clock.Duration(10_000_000_000)
	// probeRTTDuration is how long cwnd is held at the minimum in ProbeRTT.
	probeRTTDuration = clock.Duration(200_000_000)
	// cwndGain constants from the BBRv2 draft.
	startupCwndGainNum = 2
	startupCwndGainDen = 1
	drainPacingGainNum = 1
	drainPacingGainDen = 1 // applied as reciprocal of 2/ln2 below
	// probeRTTCwndPackets is the four-packet ProbeRTT window.
	probeRTTCwndPackets = 4
	// initialCwndPackets follows RFC 9002's 10 * maxDatagramSize initial
	// window; BBR keeps at least this until real samples exist.
	initialCwndPackets = 10
)

// pacingGain values expressed as rational numbers for exact arithmetic.
var (
	startupPacingGain = rational{num: 289, den: 100} // 2/ln2 ~ 2.885
	drainPacingGain   = rational{num: 100, den: 289} // reciprocal
	probeBWGainUp     = rational{num: 125, den: 100} // 1.25
	probeBWGainDown   = rational{num: 75, den: 100}  // 0.75
	unityGain         = rational{num: 1, den: 1}
)

type rational struct {
	num int64
	den int64
}

func (r rational) apply(x int64) int64 {
	if x <= 0 {
		return 0
	}
	return x * r.num / r.den
}

// rateEntry is one round's maximum delivery-rate sample.
type rateEntry struct {
	rate  int64
	round uint64
}

// Config parameterizes a Controller. The zero value is valid and selects
// BBRv2 draft defaults plus a 1200-byte datagram size.
type Config struct {
	// MaxDatagramSize is the packet size used for packet-count based windows.
	MaxDatagramSize int
	// MinCwndPackets overrides the RFC 9002 two-packet minimum window.
	MinCwndPackets int
	// InitialCwndPackets overrides the 10-packet initial window.
	InitialCwndPackets int
	// LossThresholdNum/Den override the 2/100 loss exit threshold.
	LossThresholdNum, LossThresholdDen int
	// ECNAlphaNum/Den override the 1/2 ECN marking threshold.
	ECNAlphaNum, ECNAlphaDen int
}

func (c *Config) defaults() {
	if c.MaxDatagramSize <= 0 {
		c.MaxDatagramSize = 1200
	}
	if c.MinCwndPackets <= 0 {
		c.MinCwndPackets = 2
	}
	if c.InitialCwndPackets <= 0 {
		c.InitialCwndPackets = initialCwndPackets
	}
	if c.LossThresholdNum <= 0 || c.LossThresholdDen <= 0 {
		c.LossThresholdNum = lossExitThresholdNum
		c.LossThresholdDen = lossExitThresholdDen
	}
	if c.ECNAlphaNum <= 0 || c.ECNAlphaDen <= 0 {
		c.ECNAlphaNum = ecnAlphaNum
		c.ECNAlphaDen = ecnAlphaDen
	}
}

// Controller is the BBRv2 state machine.
type Controller struct {
	cfg   Config
	clock clock.Clock

	state      State
	probePhase ProbePhase

	// Model variables.
	btlBw       int64 // bytes/second, max of the filter
	btlBwFilter []rateEntry
	minRTT      clock.Duration
	minRTTTime  clock.Time

	// BDP-derived bounds and the explicit inflight_hi / inflight_lo edges.
	bdp        int64 // bytes
	cwnd       int
	inflight   int
	inflightHi int // 0 means "unbounded so far"
	inflightLo int // 0 means "no lower bound imposed yet"
	pacingRate int64

	// Round tracking: a round ends when every packet outstanding at the
	// round start has been acknowledged, lost or discarded.
	roundCount   uint64
	roundEndPkt  uint64 // absolute packet number that ends the round
	lastSentPkt  uint64
	deliveredPkt uint64 // running count of delivered (acked+lost) packets
	roundArmed   bool

	// Startup bookkeeping.
	lastStartupBw  int64
	stagnantRounds int
	startupDone    bool

	// ProbeRTT bookkeeping.
	probeRTTStart clock.Time

	// Per-round aggregation of loss / ECN signals, evaluated at round end.
	roundAckedPkts int
	roundLostPkts  int
	roundCEPkts    int

	// Lifecycle.
	started bool
}

// New constructs a Controller bound to the given clock.
func New(c clock.Clock, cfg Config) *Controller {
	cfg.defaults()
	cc := &Controller{
		cfg:        cfg,
		clock:      c,
		state:      Startup,
		probePhase: Refill,
		minRTT:     0,
		cwnd:       cfg.InitialCwndPackets * cfg.MaxDatagramSize,
		inflightHi: 0,
		inflightLo: 0,
	}
	cc.recomputePacingRate()
	return cc
}

// minCwnd is the hard floor enforced on every cwnd update.
func (c *Controller) minCwnd() int {
	return c.cfg.MinCwndPackets * c.cfg.MaxDatagramSize
}
