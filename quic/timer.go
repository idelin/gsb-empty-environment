package quic

import "prescreen.local/ps-b942e73690/clock"

// RFC 9002 Appendix A.6/A.7 constants.
const (
	// ptoBackoffExponent bounds the doubling; timer is 2^ptoCount * base.
	ptoTimerGranularity = clock.Duration(1_000_000) // 1 ms
)

// ptoDuration computes the Probe Timeout for the supplied space.
//
//	PTO = smoothed_rtt + max(4*rttvar, kGranularity) + max_ack_delay
//
// max_ack_delay is included only in the ApplicationData space and only after
// the handshake has been confirmed (RFC 9002 Section 6.2.2.1). While the
// handshake is unconfirmed, the PTO of the earliest (Initial or Handshake)
// space is doubled per Appendix A.7 because the server may be limited by
// anti-amplification.
func (h *Handler) ptoDuration(space Space) clock.Duration {
	d := h.rtt.SmoothedRTT()
	quarter := 4 * h.rtt.RTTvar()
	if quarter < ptoTimerGranularity {
		quarter = ptoTimerGranularity
	}
	d += quarter
	if space == SpaceAppData && h.handshakeConfirmed {
		d += h.cfg.MaxAckDelay
	}
	if !h.handshakeConfirmed && space != SpaceAppData {
		d *= 2
	}
	return d
}

// earliestAckElicitingSpace returns the lowest-numbered space that still has
// ack-eliciting packets in flight, or false if none do.
func (h *Handler) earliestAckElicitingSpace() (Space, bool) {
	for i := range h.spaces {
		if h.spaces[i].ackElicitingInFlight > 0 {
			return Space(i), true
		}
	}
	return 0, false
}

// setLossDetectionTimer implements RFC 9002 Appendix A.6 SetLossDetectionTimer.
func (h *Handler) setLossDetectionTimer() {
	now := h.clock.Now()
	// Earliest loss time wins among all spaces (the "loss time" arm).
	var earliestLoss clock.Time
	haveLoss := false
	lossDelay := h.lossTimeThreshold()
	for i := range h.spaces {
		s := &h.spaces[i]
		if !s.haveAcked || len(s.history) == 0 {
			continue
		}
		for _, p := range s.history {
			if p.PacketNumber < s.largestAcked {
				t := p.SendTime.Add(lossDelay)
				if !haveLoss || t.Before(earliestLoss) {
					earliestLoss = t
					haveLoss = true
				}
				break // history is ascending: first candidate is the earliest
			}
		}
	}

	space, hasPTO := h.earliestAckElicitingSpace()
	if hasPTO {
		s := &h.spaces[space]
		base := h.ptoDuration(space)
		// Backoff: 2^ptoCount (ptoCount was incremented on each prior PTO).
		timeout := base << uint(s.ptoCount)
		start := s.lastAckElicitingTime
		if start == 0 {
			start = now
		}
		ptoDeadline := start.Add(timeout)
		if haveLoss && !ptoDeadline.Before(earliestLoss) {
			h.arm(AlarmLoss, earliestLoss)
		} else {
			h.arm(AlarmPTO, ptoDeadline)
		}
		return
	}
	if haveLoss {
		h.arm(AlarmLoss, earliestLoss)
		return
	}
	h.alarmSet = false
	h.alarmKind = AlarmNone
}

func (h *Handler) arm(kind AlarmKind, t clock.Time) {
	h.alarmSet = true
	h.alarmKind = kind
	h.alarmTime = t
}

// Alarm reports whether a timer is armed and, if so, its kind and deadline.
func (h *Handler) Alarm() (kind AlarmKind, deadline clock.Time, armed bool) {
	return h.alarmKind, h.alarmTime, h.alarmSet
}

// AlarmDue reports whether the armed timer has expired at the current time.
func (h *Handler) AlarmDue() bool {
	if !h.alarmSet {
		return false
	}
	return !h.clock.Now().Before(h.alarmTime)
}

// OnTimeout must be invoked by the caller when AlarmDue reports true. It
// implements RFC 9002 Appendix A.7 OnLossDetectionTimeout.
func (h *Handler) OnTimeout() (space Space, ptoBackoff int, err error) {
	now := h.clock.Now()
	if !h.alarmSet {
		return 0, 0, nil
	}
	kind := h.alarmKind
	if kind == AlarmLoss {
		// Time-threshold losses across every space, then re-arm.
		for i := range h.spaces {
			h.detectLoss(Space(i), now)
		}
		h.setLossDetectionTimer()
		return 0, 0, nil
	}

	// PTO: arm the probe in the earliest active space and back off.
	sp, ok := h.earliestAckElicitingSpace()
	if !ok {
		h.setLossDetectionTimer()
		return 0, 0, nil
	}
	s := &h.spaces[sp]
	s.ptoCount++
	if h.OnPTO != nil {
		h.OnPTO(now, sp, s.ptoCount)
	}
	h.setLossDetectionTimer()
	return sp, s.ptoCount, nil
}

// HandshakeConfirmed marks the handshake confirmed (RFC 9002 Section 6.2.2.1):
// it changes ack_delay handling, stops Initial/Handshake PTO doubling and
// resets the min_rtt filter.
func (h *Handler) HandshakeConfirmed() {
	if h.handshakeConfirmed {
		return
	}
	h.handshakeConfirmed = true
	h.rtt.SetHandshakeConfirmed(h.clock.Now())
	h.setLossDetectionTimer()
}

// SetPeerAwaitingAddressValidation lets a server stack toggle the
// anti-amplification state; it only affects documentation/arm selection.
func (h *Handler) SetPeerAwaitingAddressValidation(wait bool) {
	h.peerAwaitingAddressValidation = wait
}

// DiscardSpace implements RFC 9002 Section 6.4: when a space is abandoned
// (Initial after handshake confirmed, Handshake after handshake completion),
// all of its outstanding packets are removed. They are NOT losses: the
// congestion controller is told via OnDiscarded so bytes_in_flight drops
// without entering the loss/ECN statistics.
func (h *Handler) DiscardSpace(space Space) error {
	if space < SpaceInitial || space > SpaceAppData {
		return ErrUnknownSpace
	}
	s := &h.spaces[space]
	discarded := 0
	for _, p := range s.history {
		if p.InFlight {
			discarded += p.Size
			h.bytesInFlight -= p.Size
		}
	}
	if discarded > 0 && h.cc != nil {
		h.cc.OnDiscarded(discarded)
	}
	s.history = nil
	s.ackElicitingInFlight = 0
	s.lastAckElicitingPkt = nil
	s.lastAckElicitingTime = 0
	s.ptoCount = 0
	h.setLossDetectionTimer()
	return nil
}

// SpaceStats exposes test/observability state for one space.
type SpaceStats struct {
	InFlight             int
	LargestAcked         uint64
	HaveAcked            bool
	AckElicitingInFlight int
	PTOCount             int
	HistoryLen           int
}

// Stats returns a snapshot of one space.
func (h *Handler) Stats(space Space) SpaceStats {
	s := &h.spaces[space]
	inflight := 0
	for _, p := range s.history {
		if p.InFlight {
			inflight += p.Size
		}
	}
	return SpaceStats{
		InFlight:             inflight,
		LargestAcked:         s.largestAcked,
		HaveAcked:            s.haveAcked,
		AckElicitingInFlight: s.ackElicitingInFlight,
		PTOCount:             s.ptoCount,
		HistoryLen:           len(s.history),
	}
}
