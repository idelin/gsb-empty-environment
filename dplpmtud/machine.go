package dplpmtud

import "time"

// Enable implements the DISABLED -> BASE transition (RFC 8899 section 5.5.1).
func (m *Machine) Enable() error {
	m.mu.Lock()
	if m.state != StateDisabled {
		m.mu.Unlock()
		return ErrAlreadyEnabled
	}
	m.resetLocked()
	m.enterLocked(StateBase)
	m.sendBaseProbeLocked()
	m.mu.Unlock()
	return nil
}

// Disable stops discovery and returns the machine to DISABLED. All timers are
// cleared and the guaranteed MinMPS remains available to the transport.
func (m *Machine) Disable() {
	m.mu.Lock()
	m.enterLocked(StateDisabled)
	m.clearTimersLocked()
	m.mu.Unlock()
}

// resetLocked restores the initial discovery variables (used by ENABLE).
func (m *Machine) resetLocked() {
	m.basePMTU = m.cfg.BasePMTU
	m.maxPMTU = m.cfg.MaxPMTU
	m.confirmedPMTU = m.cfg.BasePMTU
	m.probeSize = 0
	m.probeCount = 0
	m.searchLow = 0
	m.searchHigh = 0
	m.blackHole = false
	m.clearTimersLocked()
}

// enterLocked changes state and fires the transition hook. The hook contract
// forbids re-entrant calls, so invoking it under the lock is safe for
// read-only observers that respect the documented contract.
func (m *Machine) enterLocked(to State) {
	from := m.state
	m.state = to
	if m.onChange != nil && from != to {
		m.onChange(from, to)
	}
}

func (m *Machine) clearTimersLocked() {
	m.probeDeadline = time.Time{}
	m.raiseDeadline = time.Time{}
	m.errorDeadline = time.Time{}
}

// sendBaseProbeLocked arms and transmits a BASE_PLPMTU probe.
func (m *Machine) sendBaseProbeLocked() {
	m.probeSize = m.basePMTU
	m.probeCount = 0
	m.armProbeLocked()
}

func (m *Machine) armProbeLocked() {
	m.probesSent++
	m.probeDeadline = m.clock.Now().Add(m.cfg.ProbeTimeout)
	m.sender.SendProbe(m.probeSize)
}

// Poll evaluates timers at the current time. Transports should call Poll from
// their event loop (at least as often as ProbeTimeout), or schedule wakeups
// using ProbeDeadline/RaiseDeadline/ErrorDeadline.
func (m *Machine) Poll() {
	m.mu.Lock()
	now := m.clock.Now()
	switch m.state {
	case StateBase, StateSearch:
		if !m.probeDeadline.IsZero() && !now.Before(m.probeDeadline) {
			m.handleProbeTimeoutLocked()
		}
	case StateSearchComplete:
		if !m.raiseDeadline.IsZero() && !now.Before(m.raiseDeadline) {
			m.handleRaiseTimerLocked()
		}
	case StateError:
		if !m.errorDeadline.IsZero() && !now.Before(m.errorDeadline) {
			m.errorDeadline = time.Time{}
			m.enterLocked(StateBase)
			m.sendBaseProbeLocked()
		}
	}
	m.mu.Unlock()
}

// ProbeDeadline returns the next probe-timer deadline, or the zero time when no
// probe is outstanding.
func (m *Machine) ProbeDeadline() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.probeDeadline
}

// RaiseDeadline returns the PMTU_RAISE_TIMER deadline used in SEARCH_COMPLETE.
func (m *Machine) RaiseDeadline() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.raiseDeadline
}

// ErrorDeadline returns the retry deadline used while in ERROR.
func (m *Machine) ErrorDeadline() time.Time {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.errorDeadline
}

// handleProbeTimeoutLocked accounts one failed attempt for the probe in
// flight and either retransmits it (counter below MAX_PROBES) or declares the
// probe size lost (counter exhausted).
func (m *Machine) handleProbeTimeoutLocked() {
	m.probeCount++
	m.probesFailed++
	if m.probeCount < m.cfg.MaxProbes {
		// Retransmit the same probe; RFC 8899 requires MAX_PROBES
		// consecutive failures before changing any PLPMTU variable.
		m.armProbeLocked()
		return
	}
	m.probeDeadline = time.Time{}
	m.probeExhaustedLocked()
}

// ProbeLost reports that the probe of the given size has been detected lost
// by the transport (for example a probe-specific retransmission limit). A
// single call counts as one failed attempt; the size is only abandoned once
// MAX_PROBES consecutive failures accumulate. It is the explicit counterpart
// of the internal probe timer; most integrations only need one of the two.
func (m *Machine) ProbeLost(size int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.state != StateBase && m.state != StateSearch {
		return
	}
	if size != m.probeSize {
		return
	}
	m.handleProbeTimeoutLocked()
}

// probeExhaustedLocked runs when MAX_PROBES consecutive probe failures have
// been recorded for probeSize (RFC 8899 section 5.5, item "Probe loss").
func (m *Machine) probeExhaustedLocked() {
	switch m.state {
	case StateBase:
		// BASE probes exhausted: the minimum supported size itself appears
		// black-holed. Enter ERROR and retry later rather than spinning.
		m.enterErrorLocked()
	case StateSearch:
		m.searchExhaustedLocked()
	}
}

// enterErrorLocked implements entry into ERROR (RFC 8899 section 5.5.5).
func (m *Machine) enterErrorLocked() {
	m.probeDeadline = time.Time{}
	m.raiseDeadline = time.Time{}
	m.errorDeadline = m.clock.Now().Add(m.cfg.ErrorRetryTimer)
	m.enterLocked(StateError)
}

// nextCandidateLocked returns the next PROBED_SIZE strictly above searchLow,
// or searchHigh when the additive step would overshoot.
func (m *Machine) nextCandidateLocked() int {
	switch m.cfg.Mode {
	case SearchStep:
		cand := m.searchLow + m.cfg.SearchStep
		if cand >= m.searchHigh {
			return m.searchHigh
		}
		return cand
	default:
		// Ceiling midpoint guarantees progress toward searchHigh.
		return m.searchLow + (m.searchHigh-m.searchLow+1)/2
	}
}

// startSearchLocked enters SEARCH and explores upward from the confirmed size
// toward maxPMTU. Used after a validated base probe and after PMTU_RAISE_TIMER.
func (m *Machine) startSearchLocked() {
	m.blackHole = false
	m.searchLow = m.confirmedPMTU
	m.searchHigh = m.maxPMTU
	m.enterLocked(StateSearch)
	m.sendNextSearchProbeLocked()
}

// startBlackHoleProbeLocked launches the Black Hole Probe procedure of RFC
// 8899 section 5.1.4: non-probe data loss (or a validated PTB) is treated as
// a signal, never as proof, so the base probe is re-validated and the range
// below the previously confirmed size is searched in-band.
func (m *Machine) startBlackHoleProbeLocked() {
	m.blackHole = true
	m.confirmedPMTU = m.basePMTU
	m.searchLow = m.basePMTU
	m.searchHigh = m.probeSize
	if m.searchHigh <= m.searchLow {
		m.searchHigh = m.searchLow
	}
	m.enterLocked(StateSearch)
	m.sendNextSearchProbeLocked()
}

// sendNextSearchProbeLocked arms the next candidate, or completes the search
// when the range has converged.
func (m *Machine) sendNextSearchProbeLocked() {
	if m.searchLow >= m.searchHigh {
		m.completeSearchLocked()
		return
	}
	m.probeSize = m.nextCandidateLocked()
	if m.probeSize <= m.searchLow {
		m.completeSearchLocked()
		return
	}
	m.probeCount = 0
	m.armProbeLocked()
}

// completeSearchLocked moves to SEARCH_COMPLETE with the validated PLPMTU and
// arms PMTU_RAISE_TIMER (RFC 8899 section 5.5.3).
func (m *Machine) completeSearchLocked() {
	m.confirmedPMTU = m.searchLow
	m.probeSize = 0
	m.probeDeadline = time.Time{}
	m.blackHole = false
	m.raiseDeadline = m.clock.Now().Add(m.cfg.RaiseTimer)
	m.enterLocked(StateSearchComplete)
}

// searchExhaustedLocked handles a failed probe in SEARCH by tightening the
// upper bound and continuing below it.
func (m *Machine) searchExhaustedLocked() {
	m.searchHigh = m.probeSize - 1
	if m.searchHigh < m.searchLow {
		m.searchHigh = m.searchLow
	}
	m.sendNextSearchProbeLocked()
}

// ProbeAcked reports confirmation of the outstanding probe. size must match
// the probe currently in flight; stale acknowledgements are ignored.
func (m *Machine) ProbeAcked(size int) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if size != m.probeSize {
		return
	}
	switch m.state {
	case StateBase:
		m.probesAcked++
		m.probeDeadline = time.Time{}
		m.confirmedPMTU = m.basePMTU
		m.startSearchLocked()
	case StateSearch:
		m.probesAcked++
		m.probeDeadline = time.Time{}
		m.searchLow = size
		m.confirmedPMTU = size
		m.sendNextSearchProbeLocked()
	case StateSearchComplete:
		// Probe packets are not outstanding in this state; a stray
		// acknowledgement cannot change the confirmed PLPMTU.
	case StateError:
		// SPM: base validated while in ERROR -> BASE, then search again.
		m.probesAcked++
		m.errorDeadline = time.Time{}
		m.confirmedPMTU = m.basePMTU
		m.enterLocked(StateBase)
		m.startSearchLocked()
	}
}

// DataLost reports loss of non-probe application data (RFC 8899 section
// 5.1.4). It is deliberately distinct from probe loss: data loss never
// consumes MAX_PROBES and never shrinks a PLPMTU variable by itself. It only
// triggers an in-band Black Hole Probe to re-validate the path.
func (m *Machine) DataLost() {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.dataLossEvents++
	switch m.state {
	case StateBase, StateError, StateDisabled:
		// Nothing above the base is in use, or discovery is off; the base
		// probe already running (or the ERROR retry) will resolve this.
		return
	case StateSearch:
		// Re-anchor: data loss means the current candidate cannot be
		// trusted; validate the base and search the reduced range.
		m.probeDeadline = time.Time{}
		m.startBlackHoleProbeLocked()
	case StateSearchComplete:
		m.raiseDeadline = time.Time{}
		m.probeSize = m.confirmedPMTU
		m.startBlackHoleProbeLocked()
	}
}

// HandlePTB processes an in-band ICMP/ICMPv6 Packet Too Big message carrying
// the reported link MTU (ptbMTU). PTB messages are unauthenticated, so they
// are accepted only when all of the following hold (anti-spoofing range
// validation, RFC 8899 section 5.2):
//
//   - discovery is enabled and a probe/data context exists;
//   - ptbMTU >= MIN_PLPMTU (never go below the supported floor);
//   - ptbMTU is smaller than the size the signal is allowed to shrink
//     (PROBED_SIZE in SEARCH, the effective PLPMTU otherwise), so an
//     attacker-injected "MTU is huge" message can never raise the path size
//     or interfere with an in-flight search.
//
// A valid PTB immediately lowers MAX_PLPMTU and forces an in-band Black Hole
// Probe; the rejected case returns ErrInvalidPTB and changes nothing.
func (m *Machine) HandlePTB(ptbMTU int) error {
	m.mu.Lock()
	defer m.mu.Unlock()

	if m.state == StateDisabled {
		m.ptbRejected++
		return ErrInvalidPTB
	}

	upper := m.effectivePLPMTULocked()
	if m.state == StateSearch && m.probeSize > 0 {
		upper = m.probeSize
	}

	if ptbMTU < m.cfg.MinPMTU || ptbMTU >= upper {
		m.ptbRejected++
		return ErrInvalidPTB
	}

	m.ptbAccepted++
	m.maxPMTU = ptbMTU

	switch m.state {
	case StateBase, StateError:
		// The base itself was reported too big: lower BASE_PLPMTU and keep
		// validating in-band. MIN_PLPMTU remains the hard floor.
		if ptbMTU < m.basePMTU {
			m.basePMTU = ptbMTU
			m.confirmedPMTU = ptbMTU
		}
		if m.state == StateError {
			m.errorDeadline = time.Time{}
			m.enterLocked(StateBase)
		}
		m.probeDeadline = time.Time{}
		m.sendBaseProbeLocked()
	case StateSearch:
		m.probeDeadline = time.Time{}
		m.startBlackHoleProbeLocked()
	case StateSearchComplete:
		m.raiseDeadline = time.Time{}
		m.probeSize = m.confirmedPMTU
		m.startBlackHoleProbeLocked()
	}
	return nil
}

// handleRaiseTimerLocked implements PMTU_RAISE_TIMER expiry: restart the
// search so a previously shrunk PLPMTU can grow back when the path recovers.
func (m *Machine) handleRaiseTimerLocked() {
	m.raiseDeadline = time.Time{}
	m.startSearchLocked()
}

// CurrentPLPMTU returns the PLPMTU the transport should use right now for
// non-probe packets:
//
//   - SEARCH_COMPLETE: the confirmed PLPMTU;
//   - SEARCH/BASE/ERROR: BASE_PLPMTU (the conservative safe size);
//   - DISABLED: MIN_PLPMTU.
func (m *Machine) CurrentPLPMTU() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.effectivePLPMTULocked()
}

func (m *Machine) effectivePLPMTULocked() int {
	switch m.state {
	case StateSearchComplete:
		return m.confirmedPMTU
	case StateDisabled:
		return m.cfg.MinPMTU
	default:
		return m.basePMTU
	}
}

// CurrentMPS returns the Maximum Packet Size currently available to the
// transport, derived from the effective PLPMTU minus HeaderOverhead. It is
// clamped to MinMPS, so the returned value can never fall below the minimum
// guarantee even while a black hole is being recovered.
func (m *Machine) CurrentMPS() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	mps := m.effectivePLPMTULocked() - m.cfg.HeaderOverhead
	if mps < m.cfg.MinMPS {
		return m.cfg.MinMPS
	}
	return mps
}

// BlackHoleProbeActive reports whether the machine is currently running the
// Black Hole Probe procedure (RFC 8899 section 5.1.4) after data loss or a
// validated PTB, rather than a normal upward SEARCH.
func (m *Machine) BlackHoleProbeActive() bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.blackHole
}
