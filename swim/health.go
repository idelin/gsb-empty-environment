package swim

import "math"

// HealthScorer is the Local Health Awareness saturating counter.
//
// Score is zero for a healthy node and increases when the local detector sees
// timeouts, must refute a self-suspicion, or processes an inbound probe too
// late. Successful probes reduce the score. The multiplier is a linear,
// proportional stretch capped by HealthConfig.MaxMultiplier.
type HealthScorer struct {
	cfg HealthConfig

	score           float64
	probeTimeouts   uint64
	selfRefutations uint64
	lateProbes      uint64
	probeSuccesses  uint64
}

// NewHealthScorer creates a scorer starting at zero.
func NewHealthScorer(cfg HealthConfig) *HealthScorer {
	if cfg.MaxScore <= 0 {
		cfg = DefaultHealthConfig()
	}
	if cfg.MaxMultiplier < 1 {
		cfg.MaxMultiplier = 8
	}
	return &HealthScorer{cfg: cfg}
}

// Score returns the current raw health score.
func (h *HealthScorer) Score() float64 {
	if h == nil {
		return 0
	}
	return h.score
}

// Multiplier returns the current time/interval stretching factor.
func (h *HealthScorer) Multiplier() float64 {
	if h == nil {
		return 1
	}
	ratio := h.score / h.cfg.MaxScore
	if ratio < 0 {
		ratio = 0
	}
	if ratio > 1 {
		ratio = 1
	}
	multiplier := 1 + ratio*(h.cfg.MaxMultiplier-1)
	return math.Max(1, math.Min(h.cfg.MaxMultiplier, multiplier))
}

// RecordProbeTimeout increases degradation after a direct or indirect probe
// waited beyond its threshold.
func (h *HealthScorer) RecordProbeTimeout() {
	if h == nil {
		return
	}
	h.probeTimeouts++
	h.add(h.cfg.ProbeTimeoutPenalty)
}

// RecordSelfRefutation increases degradation when this node had to broadcast a
// higher-incarnation Alive refutation.
func (h *HealthScorer) RecordSelfRefutation() {
	if h == nil {
		return
	}
	h.selfRefutations++
	h.add(h.cfg.SelfRefutationPenalty)
}

// RecordLateProbe increases degradation when an inbound Probe sat in the
// processing inbox beyond the configured latency threshold. This models a
// local CPU stall or scheduling delay.
func (h *HealthScorer) RecordLateProbe() {
	if h == nil {
		return
	}
	h.lateProbes++
	h.add(h.cfg.LateProbePenalty)
}

// RecordProbeSuccess recovers some health after a successful direct or
// relayed acknowledgement.
func (h *HealthScorer) RecordProbeSuccess() {
	if h == nil {
		return
	}
	h.probeSuccesses++
	h.score -= h.cfg.ProbeSuccessRecovery
	if h.score < 0 {
		h.score = 0
	}
}

// Counters returns the event counts behind the score.
func (h *HealthScorer) Counters() (timeouts, refutations, lateProbes, successes uint64) {
	if h == nil {
		return 0, 0, 0, 0
	}
	return h.probeTimeouts, h.selfRefutations, h.lateProbes, h.probeSuccesses
}

func (h *HealthScorer) add(amount float64) {
	h.score += amount
	if h.score > h.cfg.MaxScore {
		h.score = h.cfg.MaxScore
	}
}
