package rtp

// RFC 3550 Appendix A.1 constants.
const (
	// MaxDropout is the largest forward jump (modulo 65536) treated as an
	// ordinary permissible gap / in-order progress.
	MaxDropout = 3000
	// MaxMisorder is the largest backward displacement (in packets) that
	// is still treated as a duplicate/reordered packet instead of a source
	// restart candidate.
	MaxMisorder = 100
	// MinSequential is the number of consecutive in-order packets required
	// before a new source is declared valid.
	MinSequential = 2
)

// SeqState is the RFC 3550 Appendix A.1 per-source sequence-number state
// machine (the reference "seq_t" structure), extended with the A.3 interval
// counters and the A.8 jitter estimator.
//
// The zero value is not usable; construct with NewSeqState (which performs
// the documented new-source arming: init_seq(first) followed by
// max_seq = first-1 and probation = MIN_SEQUENTIAL).
//
// SeqState is not safe for concurrent use; a media server typically owns one
// instance per SSRC behind its receive goroutine or an external mutex.
type SeqState struct {
	// BaseSeq is the base (first validated) 16-bit sequence number.
	BaseSeq uint16
	// MaxSeq is the highest 16-bit sequence number seen in the current cycle.
	MaxSeq uint16
	// Cycles is the accumulated 64K-cycle offset, exactly as the reference
	// code: it increases by RTPSeqMod (65536) for every 65535 -> 0 wrap.
	Cycles uint32
	// BadSeq is the last "very large jump" sequence plus one; initialized
	// to RTPSeqMod+1 so no 16-bit sequence matches it.
	BadSeq uint32
	// Probation is the number of consecutive sequential packets still
	// required before the source is valid; zero means valid.
	Probation int

	// Received counts packets accepted on the normal paths (including
	// duplicates and within-window reorderings).
	Received uint32

	// Interval baselines for the A.3 fraction-lost calculation.
	ExpectedPrior uint32
	ReceivedPrior uint32

	// Jitter is the RFC 3550 A.8 estimator in RTP timestamp units.
	JitterEst JitterEstimator
}

// NewSeqState allocates state for a newly heard source whose first packet
// carries firstSeq. The first packet should still be fed to Update so that
// probation can advance.
func NewSeqState(firstSeq uint16) *SeqState {
	s := &SeqState{}
	s.initSeq(firstSeq)
	// RFC 3550 A.1 new-source arming (uint16 subtraction wraps at 0).
	s.MaxSeq = firstSeq - 1
	s.Probation = MinSequential
	return s
}

// initSeq mirrors the reference init_seq: reset the sequence tracking for a
// (re)synchronized source. Probation is intentionally left unchanged.
func (s *SeqState) initSeq(seq uint16) {
	s.BaseSeq = seq
	s.MaxSeq = seq
	s.Cycles = 0
	s.BadSeq = RTPSeqMod + 1
	s.Received = 0
	s.ExpectedPrior = 0
	s.ReceivedPrior = 0
	s.JitterEst.Reset()
}

// Valid reports whether probation has completed and the source is valid.
func (s *SeqState) Valid() bool { return s.Probation == 0 }

// ExtendedMaxSeq returns the 32-bit extended highest sequence number:
// Cycles (a multiple of 65536) plus MaxSeq.
func (s *SeqState) ExtendedMaxSeq() uint32 { return s.Cycles + uint32(s.MaxSeq) }

// Expected returns the A.3 cumulative expected packet count:
// (cycles + max_seq) - base_seq.
func (s *SeqState) Expected() uint32 {
	return s.Cycles + uint32(s.MaxSeq) - uint32(s.BaseSeq)
}

// CumulativeLost returns the signed A.3 cumulative packets lost
// (expected - received). It is negative when duplicates (or late reorders
// counted as received) make received exceed expected.
func (s *SeqState) CumulativeLost() int32 {
	return int32(s.Expected()) - int32(s.Received)
}

// Update feeds one received 16-bit sequence number through the A.1 machine.
// It returns true when the packet is accepted and counted in Received (the
// in-order/permissible-gap, wrap and duplicate/reorder paths), and false for
// probation packets and for the first packet of a large-jump resync candidate.
func (s *SeqState) Update(seq uint16) bool {
	if s.Probation > 0 {
		// All arithmetic is modulo 2^16, so seq == MaxSeq+1 also matches
		// the 65535 -> 0 boundary.
		if seq == s.MaxSeq+1 {
			s.Probation--
			s.MaxSeq = seq
			if s.Probation == 0 {
				// Probation complete: re-initialize at the confirming packet.
				s.initSeq(seq)
			}
		} else {
			s.Probation = MinSequential
		}
		return false
	}

	udelta := seq - s.MaxSeq // uint16 modular difference
	switch {
	case udelta < MaxDropout:
		// In order, or a forward jump within the permissible dropout gap.
		if seq < s.MaxSeq {
			// The sequence number wrapped past 65535: count another cycle.
			s.Cycles += RTPSeqMod
		}
		s.MaxSeq = seq

	case uint32(udelta) <= RTPSeqMod-MaxMisorder:
		// Very large forward jump (or a backward displacement beyond the
		// misorder window). If two consecutive bad sequences arrive, assume
		// the sender restarted and re-synchronize.
		if uint32(seq) == s.BadSeq {
			s.initSeq(seq)
			s.Probation = MinSequential
		} else {
			s.BadSeq = uint32(seq) + 1
		}
		return false

	default:
		// Duplicate or reordered packet within MAX_MISORDER: count it but do
		// not advance MaxSeq.
	}

	s.Received++
	return true
}

// ObserveTiming feeds the A.8 jitter estimator with the packet's RTP
// timestamp and its arrival time in the same clock units.
func (s *SeqState) ObserveTiming(rtpTimestamp, arrival uint32) {
	s.JitterEst.Observe(rtpTimestamp, arrival)
}

// Process feeds both the sequence machine and the jitter estimator. The
// jitter estimate is updated for every packet (as in the reference receiver),
// while the returned bool is Update's acceptance result.
func (s *SeqState) Process(seq uint16, rtpTimestamp, arrival uint32) bool {
	accepted := s.Update(seq)
	s.JitterEst.Observe(rtpTimestamp, arrival)
	return accepted
}

// LossSnapshot is the interval loss statistics produced at one RTCP report.
type LossSnapshot struct {
	// FractionLost is the 8-bit unsigned fixed-point fraction lost in the
	// interval since the previous snapshot, clamped to [0,255].
	FractionLost uint8
	// CumulativeLost is the signed cumulative loss (may be negative due to
	// duplicates).
	CumulativeLost int32
	// ExpectedInterval is the expected packet count over the interval.
	ExpectedInterval uint32
	// ReceivedInterval is the accepted packet count over the interval.
	ReceivedInterval uint32
	// LostInterval is expectedInterval - receivedInterval (signed).
	LostInterval int32
}

// SnapshotLoss computes the RFC 3550 section 6.4.1/A.3 interval fraction and
// cumulative loss, then advances the interval baselines. It is intended to
// be called once per SR/RR report interval.
func (s *SeqState) SnapshotLoss() LossSnapshot {
	expected := s.Expected()
	received := s.Received
	expectedInterval := expected - s.ExpectedPrior
	receivedInterval := received - s.ReceivedPrior
	s.ExpectedPrior = expected
	s.ReceivedPrior = received

	lostInterval := int32(expectedInterval) - int32(receivedInterval)
	var fraction uint8
	if expectedInterval > 0 {
		f := (int64(lostInterval) * 256) / int64(expectedInterval)
		if f < 0 {
			f = 0 // duplicates make the interval loss negative; report zero
		}
		if f > 255 {
			f = 255
		}
		fraction = uint8(f)
	}
	return LossSnapshot{
		FractionLost:     fraction,
		CumulativeLost:   s.CumulativeLost(),
		ExpectedInterval: expectedInterval,
		ReceivedInterval: receivedInterval,
		LostInterval:     lostInterval,
	}
}

// ReportBlock builds an RTCP reception report block for this source. lsr and
// dlr are the Last SR timestamp and Delay since last SR values (zero when
// unavailable). Calling ReportBlock advances the loss interval baseline via
// SnapshotLoss.
func (s *SeqState) ReportBlock(ssrc, lastSR, delaySinceLastSR uint32) ReportBlock {
	snap := s.SnapshotLoss()
	return ReportBlock{
		SSRC:             ssrc,
		FractionLost:     snap.FractionLost,
		CumulativeLost:   snap.CumulativeLost,
		HighestSequence:  s.ExtendedMaxSeq(),
		Jitter:           s.JitterEst.Jitter,
		LastSR:           lastSR,
		DelaySinceLastSR: delaySinceLastSR,
	}
}
