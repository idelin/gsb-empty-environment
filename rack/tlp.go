package rack

import "time"

// PTO returns the current probe timeout and whether an outstanding packet
// exists.  PTO is 2 * SRTT; when exactly one packet is in flight,
// WCDelAckT (200 ms by default) is added to cover delayed ACKs.  Before an
// SRTT is known, InitialRTO is used as the base.
func (d *Detector) PTO() (time.Duration, bool) {
	n := d.InFlight()
	if n == 0 {
		return 0, false
	}
	var pto time.Duration
	if d.srtt > 0 {
		pto = 2 * d.srtt
	} else {
		pto = d.cfg.InitialRTO
	}
	if n == 1 {
		pto += d.cfg.WCDelAckT
	}
	return pto, true
}

// PTODeadline returns the time at which the next TLP may be sent.  The timer
// is anchored at the most recent transmission or non-duplicate ACK.
func (d *Detector) PTODeadline() (time.Time, bool) {
	pto, ok := d.PTO()
	if !ok {
		return time.Time{}, false
	}
	anchor := d.ptoAnchor
	if anchor.IsZero() {
		anchor = d.latestXmit()
	}
	if anchor.IsZero() {
		return time.Time{}, false
	}
	return anchor.Add(pto), true
}

// PTORemaining returns the time until the next TLP, clamped at zero.
func (d *Detector) PTORemaining(now time.Time) (time.Duration, bool) {
	deadline, ok := d.PTODeadline()
	if !ok {
		return 0, false
	}
	remaining := deadline.Sub(now)
	if remaining < 0 {
		remaining = 0
	}
	return remaining, true
}

// OnTLPTimer fires the TLP timer at now.  It returns false if no probe is
// due, no unacknowledged tail exists, a probe is already outstanding, or the
// per-episode probe budget is exhausted.
func (d *Detector) OnTLPTimer(now time.Time) (Probe, bool) {
	if d.tlpActive || d.tlpProbeCount >= d.cfg.MaxTLPProbes {
		return Probe{}, false
	}
	deadline, ok := d.PTODeadline()
	if !ok || now.Before(deadline) {
		return Probe{}, false
	}
	return d.TailLossProbe(now)
}

// TailLossProbe sends a probe immediately, without checking the PTO
// deadline.  This is useful when the caller's timer already fired.
//
// If there is no new data to send, the highest unacknowledged, unsacked
// segment is retransmitted.  tlp_high_seq is set to the highest sequence
// number sent before the probe.
func (d *Detector) TailLossProbe(now time.Time) (Probe, bool) {
	if d.tlpActive || d.tlpProbeCount >= d.cfg.MaxTLPProbes {
		return Probe{}, false
	}
	tail := d.tailSegment()
	if tail == nil {
		return Probe{}, false
	}

	pto, _ := d.PTO()
	high := d.sndNxt
	d.tlpHighSeq = high
	d.tlpProbe = tail
	d.tlpProbeXmitTS = now
	d.tlpActive = true
	d.tlpOutcome = TLPPending
	d.tlpProbeCount++
	d.tlpDupAcks = 0
	d.retransmit(tail, now, true)
	d.ptoAnchor = now

	return Probe{
		Segment: tail,
		HighSeq: high,
		XmitTS:  now,
		PTO:     pto,
	}, true
}

// TLPProbe returns the segment used by the most recent probe.
func (d *Detector) TLPProbe() *Segment {
	return d.tlpProbe
}

// TLPDuplicateACKs returns the number of non-advancing duplicate ACKs seen
// while a probe was outstanding.
func (d *Detector) TLPDuplicateACKs() int {
	return d.tlpDupAcks
}

func (d *Detector) tailSegment() *Segment {
	var tail *Segment
	for _, s := range d.segments {
		if s.Acked || s.Sacked {
			continue
		}
		if tail == nil || SeqGreater(s.EndSeq, tail.EndSeq) {
			tail = s
		}
	}
	return tail
}

func (d *Detector) latestXmit() time.Time {
	var latest time.Time
	for _, s := range d.segments {
		if s.Acked {
			continue
		}
		if s.XmitTS.After(latest) {
			latest = s.XmitTS
		}
	}
	return latest
}

// RTODeadline computes the retransmission-timeout deadline for the oldest
// unacknowledged packet.  RACK.reo_wnd delays arming: the RTO is not allowed
// to expire before RACK.xmit_ts + RACK.reo_wnd, which prevents a reordering
// window from being mistaken for a timeout.
func (d *Detector) RTODeadline(baseRTO time.Duration) (time.Time, bool) {
	var oldest *Segment
	for _, s := range d.segments {
		if s.Acked || s.Sacked {
			continue
		}
		if oldest == nil || s.XmitTS.Before(oldest.XmitTS) {
			oldest = s
		}
	}
	if oldest == nil {
		return time.Time{}, false
	}
	deadline := oldest.XmitTS.Add(baseRTO)
	if d.haveRACK && d.reoWnd > 0 {
		delayed := d.rackXmitTS.Add(d.reoWnd)
		if delayed.After(deadline) {
			deadline = delayed
		}
	}
	return deadline, true
}
