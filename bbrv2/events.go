package bbrv2

import "prescreen.local/ps-b942e73690/clock"

// OnSent implements quic.CongestionController.
func (c *Controller) OnSent(now clock.Time, n int) {
	c.started = true
	c.inflight += n
	c.lastSentPkt++
	// The first packet sent after a round begins marks the round boundary:
	// the round ends when this packet is delivered (acked or lost).
	if !c.roundArmed {
		c.roundEndPkt = c.lastSentPkt
		c.roundArmed = true
	}
}

// OnAcked implements quic.CongestionController. rate is the delivery-rate
// sample associated with the ACK that produced this event.
func (c *Controller) OnAcked(now clock.Time, n int, rate int64) {
	if n > 0 {
		c.inflight -= n
		if c.inflight < 0 {
			c.inflight = 0
		}
		c.roundAckedPkts++
	}
	if rate > 0 {
		c.updateBtlBw(now, rate)
	}
	// A delivery event drives the round counter: once the packet that marked
	// the start of the round has been accounted for, the round is complete.
	if n > 0 {
		c.deliveredPkt++
		c.checkRoundEnd(now)
	}
	c.updateControlSignals(now)
}

// OnLost implements quic.CongestionController. Loss bytes leave inflight and
// are aggregated for the end-of-round loss-ratio check.
func (c *Controller) OnLost(now clock.Time, n int) {
	c.inflight -= n
	if c.inflight < 0 {
		c.inflight = 0
	}
	c.roundLostPkts++
	c.deliveredPkt++
	c.checkRoundEnd(now)
	c.reactToLoss(now, false)
	c.updateControlSignals(now)
}

// checkRoundEnd closes the round once the packet that marked its start has
// been delivered. Counters aggregated during the round are evaluated exactly
// once at this point.
func (c *Controller) checkRoundEnd(now clock.Time) {
	if c.roundArmed && c.deliveredPkt >= c.roundEndPkt {
		c.roundArmed = false
		c.finishRound(now)
	}
}

// OnECN implements quic.CongestionController. CE marks are counted but do not
// remove inflight bytes; they are evaluated against the ECN alpha threshold
// separately from packet loss.
func (c *Controller) OnECN(now clock.Time, ce, ackedPackets int) {
	c.roundCEPkts += ce
	c.roundAckedPkts += 0 // ACK counts were already recorded via OnAcked
	c.reactToECN(now, ce, ackedPackets)
	c.updateControlSignals(now)
}

// OnDiscarded implements quic.CongestionController for abandoned packet
// number spaces: bytes leave inflight without touching loss statistics.
func (c *Controller) OnDiscarded(n int) {
	c.inflight -= n
	if c.inflight < 0 {
		c.inflight = 0
	}
}

// CanSend reports whether the controller currently permits more in-flight
// data. BBRv2 is cwnd-limited as well as pacing-limited; this predicate
// exposes the cwnd gate for the QUIC sender.
func (c *Controller) CanSend() bool { return c.inflight < c.cwnd }

// AvailableWindow returns the remaining cwnd headroom (never negative).
func (c *Controller) AvailableWindow() int {
	w := c.cwnd - c.inflight
	if w < 0 {
		return 0
	}
	return w
}

// updateBtlBw runs the BBRv2 windowed max filter: the current round's best
// sample is retained alongside the previous btlBwFilterLen-1 rounds, and the
// overall maximum becomes btlBw.
func (c *Controller) updateBtlBw(now clock.Time, rate int64) {
	if len(c.btlBwFilter) == 0 || c.btlBwFilter[len(c.btlBwFilter)-1].round != c.roundCount {
		c.btlBwFilter = append(c.btlBwFilter, rateEntry{rate: rate, round: c.roundCount})
	} else if rate > c.btlBwFilter[len(c.btlBwFilter)-1].rate {
		c.btlBwFilter[len(c.btlBwFilter)-1].rate = rate
	}
	if len(c.btlBwFilter) > btlBwFilterLen {
		c.btlBwFilter = c.btlBwFilter[1:]
	}
	max := int64(0)
	for _, e := range c.btlBwFilter {
		if e.rate > max {
			max = e.rate
		}
	}
	c.btlBw = max
}

// updateMinRTT runs the BBRv2 min_rtt filter and triggers ProbeRTT when the
// filter has not been refreshed for minRTTFilterLen.
func (c *Controller) updateMinRTT(now clock.Time, sample clock.Duration) {
	if sample <= 0 {
		return
	}
	if c.minRTT == 0 || sample < c.minRTT {
		c.minRTT = sample
		c.minRTTTime = now
	}
	if now.Sub(c.minRTTTime) > minRTTFilterLen && c.state != ProbeRTT {
		c.enterProbeRTT(now)
	}
}

// finishRound evaluates the aggregated loss/ECN/bandwidth signals exactly
// once per round, as BBRv2 specifies.
func (c *Controller) finishRound(now clock.Time) {
	c.roundCount++
	total := c.roundAckedPkts + c.roundLostPkts
	lossRatioExceeded := total > 0 &&
		int64(c.roundLostPkts)*int64(c.cfg.LossThresholdDen) >=
			int64(total)*int64(c.cfg.LossThresholdNum)

	switch c.state {
	case Startup:
		// Growth test: btlBw must beat lastStartupBw * 5/4 within the round.
		if c.btlBw > 0 {
			target := c.lastStartupBw * startupGrowthTargetNum / startupGrowthTargetDen
			if c.btlBw >= target && c.lastStartupBw > 0 {
				c.stagnantRounds = 0
			} else {
				c.stagnantRounds++
			}
			c.lastStartupBw = c.btlBw
		}
		if c.stagnantRounds >= startupFullRounds || (lossRatioExceeded && c.btlBw > 0) {
			c.exitStartup(now)
		}
	case Drain:
		// Drain completes once the queue estimated at Startup exit is gone:
		// inflight falls to the current BDP.
		if c.bdp > 0 && int64(c.inflight) <= c.bdp {
			c.enterProbeBW(now, Cruise)
		}
	case ProbeBW:
		if c.probePhase == Up && lossRatioExceeded {
			// Upward probe found real loss: cap inflight_hi at the current
			// level and fall back to Cruise.
			c.inflightHi = c.inflight
			c.enterProbeBW(now, Cruise)
		}
		if c.roundLostPkts == 0 && c.roundCEPkts == 0 {
			c.decayInflightLo()
		}
		c.advanceProbePhase(now)
	case ProbeRTT:
		if now.Sub(c.probeRTTStart) >= probeRTTDuration {
			// Re-enter ProbeBW (or Startup if never fully established).
			if c.startupDone {
				c.enterProbeBW(now, Cruise)
			} else {
				c.state = Startup
			}
		}
	}

	// Reset per-round counters.
	c.roundAckedPkts = 0
	c.roundLostPkts = 0
	c.roundCEPkts = 0
}

// exitStartup implements the BBRv2 Startup -> Drain transition, recording the
// inflight high-water mark at the moment of exit.
func (c *Controller) exitStartup(now clock.Time) {
	c.startupDone = true
	if c.inflightHi == 0 || c.inflight < c.inflightHi {
		c.inflightHi = c.inflight
	}
	c.state = Drain
	c.probePhase = Cruise
	c.recomputeModel(now)
}

// enterProbeBW switches to a ProbeBW sub-phase.
func (c *Controller) enterProbeBW(now clock.Time, phase ProbePhase) {
	c.state = ProbeBW
	c.probePhase = phase
	c.recomputeModel(now)
}

// enterProbeRTT saves state and constrains cwnd to the four-packet window.
func (c *Controller) enterProbeRTT(now clock.Time) {
	c.state = ProbeRTT
	c.probeRTTStart = now
	// The min_rtt filter is restarted so a fresh sample can be taken.
	c.minRTT = 0
	c.minRTTTime = now
	c.clampCwnd()
}

// advanceProbePhase walks the BBRv2 Cruise -> Refill -> Up -> Down -> Cruise
// pacing-gain cycle inside ProbeBW.
func (c *Controller) advanceProbePhase(now clock.Time) {
	switch c.probePhase {
	case Cruise:
		c.probePhase = Refill
	case Refill:
		if int64(c.inflight) >= c.bdp {
			c.probePhase = Up
		}
	case Up:
		// The upward probe runs for one round, then drains.
		c.probePhase = Down
	case Down:
		c.probePhase = Cruise
	}
	c.recomputeModel(now)
}

// reactToLoss applies the immediate BBRv2 loss response: in Startup any
// above-threshold loss ends Startup; elsewhere inflight_hi is pulled in to
// the current inflight level (the "inflight_hi = inflight" cap).
func (c *Controller) reactToLoss(now clock.Time, roundBoundary bool) {
	if c.roundAckedPkts+c.roundLostPkts == 0 {
		return
	}
	exceeded := int64(c.roundLostPkts)*int64(c.cfg.LossThresholdDen) >=
		int64(c.roundAckedPkts+c.roundLostPkts)*int64(c.cfg.LossThresholdNum)
	if !exceeded {
		return
	}
	switch c.state {
	case Startup:
		if c.btlBw > 0 {
			c.exitStartup(now)
		}
	case ProbeBW:
		if c.inflightHi == 0 || c.inflight < c.inflightHi {
			c.inflightHi = c.inflight
		}
		// BBRv2 records a conservative lower bound: the pipe carried at least
		// (inflight - one lost packet) safely, so never probe below it until
		// the bound proves stale.
		lo := c.inflight - c.cfg.MaxDatagramSize
		if lo > c.inflightLo {
			c.inflightLo = lo
		}
		if c.probePhase == Up {
			c.enterProbeBW(now, Cruise)
		}
	}
}

// reactToECN applies the BBRv2 ECN response: when CE marks exceed alpha of
// the acknowledged population, inflight_hi is shrunk (and inflight_lo is
// raised as a conservative floor during ProbeBW Down).
func (c *Controller) reactToECN(now clock.Time, ce, ackedPackets int) {
	if ackedPackets <= 0 || ce <= 0 {
		return
	}
	exceeded := int64(ce)*int64(c.cfg.ECNAlphaDen) >
		int64(ackedPackets)*int64(c.cfg.ECNAlphaNum)
	if !exceeded {
		return
	}
	switch c.state {
	case Startup:
		// BBRv2 treats an ECN signal during Startup as equivalent to a loss
		// signal for exit purposes.
		if c.btlBw > 0 {
			c.exitStartup(now)
		}
	case ProbeBW:
		target := c.inflight - ce*c.cfg.MaxDatagramSize
		if target < c.minCwnd() {
			target = c.minCwnd()
		}
		if c.inflightHi == 0 || target < c.inflightHi {
			c.inflightHi = target
		}
		if target > c.inflightLo {
			c.inflightLo = target
		}
		if c.probePhase == Up {
			c.enterProbeBW(now, Down)
		}
	}
}

// decayInflightLo implements the BBRv2 forgetting rule: whenever a round
// completes without loss or ECN, the lower bound is considered potentially
// stale and reduced by one packet quantum so the controller can probe below
// it again. The floor is always the hard minimum window.
func (c *Controller) decayInflightLo() {
	if c.inflightLo == 0 {
		return
	}
	c.inflightLo -= c.cfg.MaxDatagramSize
	if c.inflightLo < c.minCwnd() {
		c.inflightLo = 0
	}
}
