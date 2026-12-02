package rca

import (
	"math"
	"time"
)

// NodeSignals holds the normalized [0,1] anomaly components of a node plus the
// raw input metrics.
type NodeSignals struct {
	ErrorRate           float64
	P99Deviation        float64
	Saturation          float64
	ErrorComponent      float64
	LatencyComponent    float64
	SaturationComponent float64
	// Severity is the weighted intrinsic anomaly evidence in [0,1].
	Severity float64
}

// ramp maps x through a Warn/Crit ramp: 0 at x<=warn, 1 at x>=crit, linear
// between. Inputs are expected on their natural scale.
func ramp(x, warn, crit float64) float64 {
	if crit <= warn {
		if x >= crit {
			return 1
		}
		return 0
	}
	if x <= warn {
		return 0
	}
	if x >= crit {
		return 1
	}
	return (x - warn) / (crit - warn)
}

func clamp01(x float64) float64 {
	if x < 0 {
		return 0
	}
	if x > 1 {
		return 1
	}
	return x
}

// computeSignals normalizes the raw node metrics into anomaly components.
func computeSignals(n Node, c Config) NodeSignals {
	ec := ramp(n.ErrorRate, c.ErrorWarn, c.ErrorCrit)
	lc := ramp(n.P99Deviation, c.LatencyWarn, c.LatencyCrit)
	sc := ramp(n.Saturation, c.SaturationWarn, c.SaturationCrit)
	// Intrinsic severity weights: error signals carry the most direct fault
	// evidence; latency and saturation corroborate resource/timeout faults.
	sev := 0.45*ec + 0.30*lc + 0.25*sc
	return NodeSignals{
		ErrorRate:           n.ErrorRate,
		P99Deviation:        n.P99Deviation,
		Saturation:          n.Saturation,
		ErrorComponent:      ec,
		LatencyComponent:    lc,
		SaturationComponent: sc,
		Severity:            clamp01(sev),
	}
}

// changePrior evaluates the time-window-decayed change prior for a node.
//
// The decay is anchored at the node anomaly onset when known (a change must
// precede the anomaly to be causal); otherwise it is anchored at refTime.
// It returns the best decay value in [0,1] (1 for a change at the anchor)
// and a pointer to the winning event (nil when no causal change exists).
func changePrior(n Node, refTime time.Time, c Config) (float64, *ChangeEvent) {
	anchor := n.AnomalyAt
	if anchor.IsZero() {
		anchor = refTime
	}
	if anchor.IsZero() {
		return 0, nil
	}

	var best float64
	var bestEvent *ChangeEvent
	for i := range n.Changes {
		ev := n.Changes[i]
		if ev.Time.IsZero() {
			continue
		}
		age := anchor.Sub(ev.Time)
		// A change after the anomaly onset cannot be its cause.
		if age < 0 {
			continue
		}
		if age > c.ChangeWindow {
			continue
		}
		halfLife := c.ChangeHalfLife
		if halfLife <= 0 {
			halfLife = DefaultChangeHalfLife
		}
		d := math.Exp(-math.Ln2 * float64(age) / float64(halfLife))
		if d > best || (d == best && bestEvent != nil && eventIDLess(ev, *bestEvent)) {
			best = d
			evCopy := ev
			bestEvent = &evCopy
		}
	}
	return clamp01(best), bestEvent
}

// eventIDLess provides a deterministic tie-break for equally decayed events;
// events have no ID so timestamps then description decide.
func eventIDLess(a, b ChangeEvent) bool {
	if !a.Time.Equal(b.Time) {
		return a.Time.Before(b.Time)
	}
	if a.Kind != b.Kind {
		return a.Kind < b.Kind
	}
	return a.Description < b.Description
}

// timeCausalScore returns exp(-age/scale) for a node onset relative to the
// earliest onset. Nodes without a timestamp receive a neutral 0.5.
func timeCausalScore(at, earliest time.Time, scale time.Duration) float64 {
	if at.IsZero() || earliest.IsZero() || scale <= 0 {
		return 0.5
	}
	age := at.Sub(earliest)
	if age < 0 {
		age = 0
	}
	return math.Exp(-float64(age) / float64(scale))
}
