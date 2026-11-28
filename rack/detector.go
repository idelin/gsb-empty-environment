package rack

import "time"

// Detector owns an RFC 8985 RACK-TLP sender scoreboard.
//
// The zero value is not usable; call New.  A Detector is not safe for
// concurrent use.
type Detector struct {
	cfg Config

	segments []*Segment
	history  []*Segment
	started  bool
	sndUna   uint32
	sndNxt   uint32
	hasNxt   bool

	rackXmitTS time.Time
	rackEndSeq uint32
	rackRTT    time.Duration
	haveRACK   bool

	srtt    time.Duration
	minRTT  time.Duration
	haveRTT bool

	reoWnd     time.Duration
	reoWndIncr int

	inRecovery        bool
	recoveryEnd       uint32
	recoveryReordered bool
	retransCount      int
	goodRecoveries    int

	eventReordered bool

	tlpActive      bool
	tlpProbe       *Segment
	tlpHighSeq     uint32
	tlpProbeXmitTS time.Time
	tlpOutcome     TLPOutcome
	tlpProbeCount  int
	tlpDupAcks     int
	ptoAnchor      time.Time
}

// New returns a Detector configured by cfg.  Zero-valued configuration
// fields are replaced with the defaults from DefaultConfig.
func New(cfg Config) *Detector {
	return &Detector{cfg: cfg.withDefaults()}
}

// Send records a newly transmitted segment covering [seq, endSeq).
//
// The caller owns the returned Segment pointer.  Sending data does not by
// itself arm the TLP timer; PTODeadline uses the latest transmission time.
func (d *Detector) Send(seq, endSeq uint32, now time.Time) *Segment {
	s := &Segment{
		Seq:         seq,
		EndSeq:      endSeq,
		XmitTS:      now,
		FirstXmitTS: now,
		XmitCount:   1,
	}
	if !d.started {
		d.started = true
		d.sndUna = seq
	}
	d.segments = append(d.segments, s)
	if !d.hasNxt || SeqGreater(endSeq, d.sndNxt) {
		d.sndNxt = endSeq
		d.hasNxt = true
	}
	d.ptoAnchor = now
	return s
}

// Retransmit updates a segment for a retransmission at now.  It clears the
// lost flag and marks the segment as retransmitted, which makes subsequent
// feedback subject to the retransmission-ambiguity guard.
//
// Retransmitting a segment while in loss recovery advances the retransmission
// count used by the reordering-window policy.
func (d *Detector) Retransmit(s *Segment, now time.Time) {
	if s == nil || s.Acked || s.Sacked {
		return
	}
	d.retransmit(s, now, false)
}

func (d *Detector) retransmit(s *Segment, now time.Time, probe bool) {
	s.XmitTS = now
	if s.FirstXmitTS.IsZero() {
		s.FirstXmitTS = now
	}
	s.XmitCount++
	s.Retransmitted = true
	s.Lost = false
	d.ptoAnchor = now
	if !probe && d.inRecovery {
		d.retransCount++
		d.refreshReoWnd()
	}
}

// Segments returns a snapshot of the current scoreboard.  The Segment
// pointers refer to live detector state and must not be mutated by callers.
func (d *Detector) Segments() []*Segment {
	out := make([]*Segment, len(d.segments))
	copy(out, d.segments)
	return out
}

// InFlight returns the number of segments that are neither cumulatively ACKed
// nor SACKed.
func (d *Detector) InFlight() int {
	n := 0
	for _, s := range d.segments {
		if !s.Acked && !s.Sacked {
			n++
		}
	}
	return n
}

// Outstanding returns the number of segments still on the scoreboard.
func (d *Detector) Outstanding() int {
	return len(d.segments)
}

// State returns a snapshot of the RACK state variables.
func (d *Detector) State() RACKState {
	return RACKState{
		XmitTS:     d.rackXmitTS,
		EndSeq:     d.rackEndSeq,
		RTT:        d.rackRTT,
		ReoWnd:     d.reoWnd,
		ReoWndIncr: d.reoWndIncr,
		SRTT:       d.srtt,
		MinRTT:     d.minRTT,
	}
}

// ReoWnd returns the currently applied reordering window.
func (d *Detector) ReoWnd() time.Duration {
	return d.reoWnd
}

// SRTT returns the smoothed RTT estimate, or zero if no sample is known.
func (d *Detector) SRTT() time.Duration {
	return d.srtt
}

// MinRTT returns the minimum RTT sample, or zero if none is known.
func (d *Detector) MinRTT() time.Duration {
	return d.minRTT
}

// SetRTT supplies external RTT estimates.  This is useful when another part
// of the transport stack already maintains SRTT and min_rtt.  A non-positive
// minRTT is replaced by srtt.
func (d *Detector) SetRTT(srtt, minRTT time.Duration) {
	if srtt < 0 {
		srtt = 0
	}
	if minRTT <= 0 {
		minRTT = srtt
	}
	d.srtt = srtt
	d.minRTT = minRTT
	d.haveRTT = d.srtt > 0 || d.minRTT > 0
	if d.srtt > 0 {
		d.refreshReoWnd()
	}
}

// TLPActive reports whether a probe is awaiting resolution.
func (d *Detector) TLPActive() bool {
	return d.tlpActive
}

// TLPOutcome returns the outcome of the most recent probe.
func (d *Detector) TLPOutcome() TLPOutcome {
	return d.tlpOutcome
}

// LastTLPHighSeq returns tlp_high_seq from the most recent probe.
func (d *Detector) LastTLPHighSeq() uint32 {
	return d.tlpHighSeq
}

// RetransmissionCount returns the number of retransmissions made during the
// current recovery episode.
func (d *Detector) RetransmissionCount() int {
	return d.retransCount
}

// InRecovery reports whether the detector currently considers the sender to
// be in loss recovery.
func (d *Detector) InRecovery() bool {
	return d.inRecovery
}

func (d *Detector) updateSRTT(sample time.Duration) {
	if sample < 0 {
		return
	}
	if !d.haveRTT {
		d.srtt = sample
		d.minRTT = sample
		d.haveRTT = true
	} else {
		if sample < d.minRTT {
			d.minRTT = sample
		}
		// RFC 6298: SRTT = 7/8 * SRTT + 1/8 * RTT.
		d.srtt = (7*d.srtt + sample) / 8
	}
	d.refreshReoWnd()
}

// reoWndTarget computes min(SRTT/4 * reo_wnd_incr, SRTT).
func (d *Detector) reoWndTarget() time.Duration {
	if d.reoWndIncr <= 0 || d.srtt <= 0 {
		return 0
	}
	w := (d.srtt / 4) * time.Duration(d.reoWndIncr)
	if w > d.srtt || w < 0 {
		return d.srtt
	}
	return w
}

// refreshReoWnd recomputes the applied reordering window.
//
// The window is zero when no reordering has ever been observed.  It is also
// held at zero while loss recovery has made at least DupThresh
// retransmissions without observing reordering, so that an inflated window
// cannot slow down an already-established recovery.
func (d *Detector) refreshReoWnd() {
	if d.reoWndIncr <= 0 || d.srtt <= 0 {
		d.reoWnd = 0
		return
	}
	if d.inRecovery && d.retransCount >= d.cfg.DupThresh && !d.recoveryReordered {
		d.reoWnd = 0
		return
	}
	d.reoWnd = d.reoWndTarget()
}

// noteReordering records one reordering event and grows the window by one
// step, capped at MaxReoWndIncr and at one SRTT.
func (d *Detector) noteReordering() {
	d.eventReordered = true
	d.goodRecoveries = 0
	if d.inRecovery {
		d.recoveryReordered = true
	}
	if d.reoWndIncr < d.cfg.MaxReoWndIncr {
		d.reoWndIncr++
	}
	d.refreshReoWnd()
}

func tupleLess(t time.Time, end uint32, rt time.Time, rend uint32) bool {
	if t.Before(rt) {
		return true
	}
	if t.Equal(rt) {
		return SeqLess(end, rend)
	}
	return false
}

func tupleGreater(t time.Time, end uint32, rt time.Time, rend uint32) bool {
	if t.After(rt) {
		return true
	}
	if t.Equal(rt) {
		return SeqGreater(end, rend)
	}
	return false
}
