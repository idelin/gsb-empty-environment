package bbrv2

import "prescreen.local/ps-b942e73690/clock"

// ObserveRTT feeds an RTT sample (typically the QUIC estimator's latest_rtt)
// into the BBRv2 min_rtt filter and refreshes the BDP/cwnd model. The QUIC
// handler calls this after every successful RTT measurement.
func (c *Controller) ObserveRTT(now clock.Time, rtt clock.Duration) {
	c.updateMinRTT(now, rtt)
	c.updateControlSignals(now)
}

// updateControlSignals recomputes the derived model variables after every
// input event. It is cheap (integer arithmetic only) and keeps cwnd and the
// pacing rate consistent with the current state at all times.
func (c *Controller) updateControlSignals(now clock.Time) {
	c.recomputeModel(now)
	c.clampCwnd()
	c.recomputePacingRate()
}

// recomputeModel derives BDP and the state-specific cwnd target.
func (c *Controller) recomputeModel(now clock.Time) {
	if c.btlBw > 0 && c.minRTT > 0 {
		// BDP = btlBw * minRTT, with nanosecond scaling.
		c.bdp = c.btlBw * int64(c.minRTT) / 1_000_000_000
	}
	target := c.cwndTarget()
	c.cwnd = target
}

// cwndTarget implements the state/phase-specific congestion window rules of
// BBRv2 and applies the inflight_hi / inflight_lo bounds.
func (c *Controller) cwndTarget() int {
	minW := c.minCwnd()
	switch c.state {
	case Startup:
		// While no model exists, grow conservatively from the initial window;
		// once BDP is known, apply the 2x Startup cwnd gain.
		if c.bdp <= 0 {
			grown := c.cwnd + c.cfg.MaxDatagramSize
			if c.inflightHi > 0 && grown > c.inflightHi {
				grown = c.inflightHi
			}
			return maxInt(grown, minW)
		}
		w := int(c.bdp) * startupCwndGainNum / startupCwndGainDen
		return c.applyBounds(w, minW)
	case Drain:
		// Drain holds the Startup-level window while pacing below unity so the
		// queue empties; bounded by inflight_hi.
		w := int(c.bdp) * startupCwndGainNum / startupCwndGainDen
		return c.applyBounds(w, minW)
	case ProbeRTT:
		// BBRv2: cwnd = 4 packets during ProbeRTT.
		w := probeRTTCwndPackets * c.cfg.MaxDatagramSize
		if w < minW {
			w = minW
		}
		return w
	case ProbeBW:
		base := int(c.bdp)
		if base <= 0 {
			base = c.cwnd
		}
		var w int
		switch c.probePhase {
		case Cruise:
			// Cruise caps cwnd at inflight_hi and never probes above it.
			w = base
			if c.inflightHi > 0 && w > c.inflightHi {
				w = c.inflightHi
			}
		case Refill:
			// Refill aims to refill the pipe to the known high-water mark.
			w = base
			if c.inflightHi > 0 {
				w = c.inflightHi
			}
		case Up:
			// Up probes one quantum above the current high-water mark.
			w = base
			if c.inflightHi > 0 {
				w = c.inflightHi
			}
			w += c.cfg.MaxDatagramSize
		case Down:
			// Down drains toward inflight_lo (or 0.75 * BDP when no lower
			// bound has been learned).
			w = base * 3 / 4
			if c.inflightLo > 0 && w < c.inflightLo {
				w = c.inflightLo
			}
			if c.inflightHi > 0 && w > c.inflightHi {
				w = c.inflightHi
			}
		}
		return c.applyBounds(w, minW)
	default:
		return maxInt(c.cwnd, minW)
	}
}

// applyBounds enforces inflight_hi (hard ceiling) and the minimum window.
func (c *Controller) applyBounds(w, minW int) int {
	if c.inflightHi > 0 && w > c.inflightHi {
		w = c.inflightHi
	}
	if w < minW {
		w = minW
	}
	return w
}

// clampCwnd guarantees the invariant cwnd >= minCwnd at every call site.
func (c *Controller) clampCwnd() {
	minW := c.minCwnd()
	if c.cwnd < minW {
		c.cwnd = minW
	}
	if c.inflightHi > 0 && c.cwnd > c.inflightHi && c.state != ProbeRTT {
		// cwnd may exceed inflight_hi transiently during Startup growth;
		// ProbeBW and Drain always respect the ceiling.
		if c.state == ProbeBW || c.state == Drain {
			c.cwnd = c.inflightHi
			if c.cwnd < minW {
				c.cwnd = minW
			}
		}
	}
}

// recomputePacingRate derives the pacing rate from btlBw and the pacing gain
// of the current state/phase. Before any bandwidth sample exists the rate is
// derived from the initial cwnd and the current RTT estimate so pacing is
// always defined.
func (c *Controller) recomputePacingRate() {
	gain := c.pacingGain()
	var base int64
	if c.btlBw > 0 {
		base = c.btlBw
	} else if c.minRTT > 0 {
		base = int64(c.cfg.InitialCwndPackets*c.cfg.MaxDatagramSize) *
			1_000_000_000 / int64(c.minRTT)
	} else {
		// No signal at all: a conservative 1200 bytes / 100 ms placeholder.
		base = int64(c.cfg.MaxDatagramSize) * 10
	}
	c.pacingRate = gain.apply(base)
	if c.pacingRate < 1 {
		c.pacingRate = 1
	}
}

// pacingGain returns the BBRv2 pacing gain for the state/phase.
func (c *Controller) pacingGain() rational {
	switch c.state {
	case Startup:
		return startupPacingGain
	case Drain:
		return drainPacingGain
	case ProbeRTT:
		return unityGain
	case ProbeBW:
		switch c.probePhase {
		case Up:
			return probeBWGainUp
		case Down:
			return probeBWGainDown
		default:
			return unityGain
		}
	default:
		return unityGain
	}
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

// Accessors for tests and observability -----------------------------------

// State returns the current top-level state.
func (c *Controller) State() State { return c.state }

// ProbePhase returns the current ProbeBW sub-phase.
func (c *Controller) ProbePhase() ProbePhase { return c.probePhase }

// Cwnd returns the current congestion window in bytes.
func (c *Controller) Cwnd() int { return c.cwnd }

// Inflight returns bytes currently in flight.
func (c *Controller) Inflight() int { return c.inflight }

// InflightHi returns the learned high-water mark (0 if still unbounded).
func (c *Controller) InflightHi() int { return c.inflightHi }

// InflightLo returns the learned lower bound (0 if none yet).
func (c *Controller) InflightLo() int { return c.inflightLo }

// SetInflightLo allows the QUIC sender (or tests) to update the lower bound.
func (c *Controller) SetInflightLo(v int) { c.inflightLo = v }

// BtlBw returns the filtered bottleneck bandwidth in bytes/second.
func (c *Controller) BtlBw() int64 { return c.btlBw }

// MinRTT returns the filtered minimum RTT.
func (c *Controller) MinRTT() clock.Duration { return c.minRTT }

// BDP returns the current bandwidth-delay product in bytes.
func (c *Controller) BDP() int64 { return c.bdp }

// PacingRate returns the current pacing rate in bytes/second.
func (c *Controller) PacingRate() int64 { return c.pacingRate }

// RoundCount returns the number of completed delivery rounds.
func (c *Controller) RoundCount() uint64 { return c.roundCount }
