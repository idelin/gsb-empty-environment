package alua

import "time"

// Clock is the time source used by damping windows. The default SystemClock
// uses time.Now; tests inject a manual clock for deterministic flap checks.
type Clock interface {
	Now() time.Time
}

// SystemClock is the production Clock.
type SystemClock struct{}

// Now returns the current wall-clock time.
func (SystemClock) Now() time.Time { return time.Now() }

// DampConfig tunes path probe jitter suppression (flap damping).
//
// A path is only declared down after FailThreshold consecutive failed probes
// (single-link blips never disturb routing). It is declared back up only
// after RecoverThreshold consecutive successful probes (hysteresis). If the
// path toggles down FlapLimit times inside FlapWindow, it is quarantined for
// Quarantine so repeated flapping cannot trigger repeated failover/STPG
// cycles; recovery requires fresh successful probes after the cooldown.
type DampConfig struct {
	// FailThreshold consecutive probe failures before LinkUp becomes false.
	FailThreshold int
	// RecoverThreshold consecutive probe successes before LinkUp becomes true.
	RecoverThreshold int
	// FlapWindow is the sliding window over which down-edges are counted.
	FlapWindow time.Duration
	// FlapLimit is the number of down-edges in FlapWindow that triggers
	// quarantine.
	FlapLimit int
	// Quarantine is how long a flapping path is forcibly kept out of routing.
	Quarantine time.Duration
}

func (c DampConfig) withDefaults() DampConfig {
	if c.FailThreshold <= 0 {
		c.FailThreshold = 3
	}
	if c.RecoverThreshold <= 0 {
		c.RecoverThreshold = 1
	}
	if c.FlapWindow <= 0 {
		c.FlapWindow = 30 * time.Second
	}
	if c.FlapLimit <= 0 {
		c.FlapLimit = 3
	}
	if c.Quarantine <= 0 {
		c.Quarantine = 10 * time.Second
	}
	return c
}

// DampResult is the outcome of one Dampener.Observe call.
type DampResult struct {
	// Usable is the damped routing eligibility after this observation.
	Usable bool
	// Changed is true when the declared up/down state toggled on this sample.
	Changed bool
	// QuarantineEntered is true only on the observation that reaches the flap
	// limit and opens a new quarantine window.
	QuarantineEntered bool
	// Down is the declared link state after the observation.
	Down bool
	// Quarantined is true when this observation entered (or stays within)
	// the flap quarantine window.
	Quarantined bool
	// DownEdges is the number of down-edges currently retained in the flap
	// window.
	DownEdges int
}

// Dampener is a single-path probe flap suppressor. It is not safe for
// concurrent use by itself; the Manager serializes observations under its
// mutex.
type Dampener struct {
	cfg DampConfig

	up           bool
	consecFail   int
	consecOK     int
	downEdges    []time.Time
	quarantineTo time.Time
}

// NewDampener creates a Dampener initialized as healthy (paths are registered
// only after the transport reports them reachable).
func NewDampener(cfg DampConfig) *Dampener {
	return &Dampener{cfg: cfg.withDefaults(), up: true}
}

// Observe feeds one probe result sampled at at and returns the damped state.
func (d *Dampener) Observe(ok bool, at time.Time) DampResult {
	result := DampResult{Usable: d.up, Down: !d.up, DownEdges: len(d.downEdges)}

	// While quarantined the path is forcibly excluded from routing; probe
	// samples are still tracked but cannot lift the quarantine early.
	if d.quarantineTo.After(at) {
		result.Usable = false
		result.Down = true
		result.Quarantined = true
		if ok {
			d.consecOK++
			d.consecFail = 0
		} else {
			d.consecOK = 0
			d.consecFail++
		}
		return result
	}

	// Quarantine just expired: require a fresh recovery streak.
	if !d.quarantineTo.IsZero() {
		d.quarantineTo = time.Time{}
		d.consecOK = 0
		d.consecFail = 0
	}

	if ok {
		d.consecFail = 0
		d.consecOK++
		if !d.up && d.consecOK >= d.cfg.RecoverThreshold {
			d.up = true
			result.Changed = true
		}
	} else {
		d.consecOK = 0
		d.consecFail++
		if d.up && d.consecFail >= d.cfg.FailThreshold {
			d.up = false
			result.Changed = true

			d.downEdges = append(d.downEdges, at)
			cutoff := at.Add(-d.cfg.FlapWindow)
			kept := d.downEdges[:0]
			for _, edge := range d.downEdges {
				if edge.After(cutoff) {
					kept = append(kept, edge)
				}
			}
			d.downEdges = kept

			if len(d.downEdges) >= d.cfg.FlapLimit {
				d.quarantineTo = at.Add(d.cfg.Quarantine)
				result.Quarantined = true
				result.QuarantineEntered = true
			}
		}
	}

	result.Usable = d.up && !d.quarantineTo.After(at)
	result.Down = !d.up
	result.DownEdges = len(d.downEdges)
	return result
}

// QuarantineUntil reports the current quarantine deadline (zero if none).
func (d *Dampener) QuarantineUntil() time.Time { return d.quarantineTo }
