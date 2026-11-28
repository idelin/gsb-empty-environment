package rack

import "time"

const (
	defaultDupThresh       = 3
	defaultWCDelAckT       = 200 * time.Millisecond
	defaultInitialRTO      = time.Second
	defaultMaxReoWndIncr   = 16
	defaultReoWndDecrAfter = 4
	defaultMaxTLPProbes    = 2
	historyLimit           = 256
)

// Config controls RACK-TLP behaviour.  The zero value is usable; omitted
// fields are replaced with the documented defaults.
type Config struct {
	// DupThresh is the duplicate-ACK threshold used by the reordering-window
	// policy.  While in loss recovery, the effective reordering window is
	// forced to zero once this many retransmissions have been made without
	// observing reordering.  Default: 3.
	DupThresh int

	// WCDelAckT is added to PTO when exactly one packet is in flight, to
	// account for delayed ACKs.  Default: 200 ms.
	WCDelAckT time.Duration

	// InitialRTO is the PTO fallback used before an SRTT estimate exists.
	// Default: 1 s.
	InitialRTO time.Duration

	// MaxReoWndIncr caps the reordering-window increment counter.
	// Default: 16.
	MaxReoWndIncr int

	// ReoWndDecrAfter is the number of consecutive recovery episodes without
	// reordering evidence after which the reordering window is reduced one
	// step.  Default: 4.
	ReoWndDecrAfter int

	// MaxTLPProbes is the number of TLP probes allowed for one tail-loss
	// episode.  Default: 2.
	MaxTLPProbes int
}

// DefaultConfig returns the RFC 8985 defaults used by this package.
func DefaultConfig() Config {
	return Config{
		DupThresh:       defaultDupThresh,
		WCDelAckT:       defaultWCDelAckT,
		InitialRTO:      defaultInitialRTO,
		MaxReoWndIncr:   defaultMaxReoWndIncr,
		ReoWndDecrAfter: defaultReoWndDecrAfter,
		MaxTLPProbes:    defaultMaxTLPProbes,
	}
}

func (c Config) withDefaults() Config {
	d := DefaultConfig()
	if c.DupThresh > 0 {
		d.DupThresh = c.DupThresh
	}
	if c.WCDelAckT > 0 {
		d.WCDelAckT = c.WCDelAckT
	}
	if c.InitialRTO > 0 {
		d.InitialRTO = c.InitialRTO
	}
	if c.MaxReoWndIncr > 0 {
		d.MaxReoWndIncr = c.MaxReoWndIncr
	}
	if c.ReoWndDecrAfter > 0 {
		d.ReoWndDecrAfter = c.ReoWndDecrAfter
	}
	if c.MaxTLPProbes > 0 {
		d.MaxTLPProbes = c.MaxTLPProbes
	}
	return d
}

// Segment is one entry in the sender's scoreboard.  Seq and EndSeq delimit
// the half-open range [Seq, EndSeq); XmitTS is the most recent transmission
// time (the retransmission time once Retransmitted is true).
type Segment struct {
	Seq           uint32
	EndSeq        uint32
	XmitTS        time.Time
	FirstXmitTS   time.Time
	Retransmitted bool
	Lost          bool
	Sacked        bool
	Acked         bool
	Spurious      bool
	XmitCount     int
	lostXmit      int
}

// Len returns the range length in serial-number arithmetic.
func (s *Segment) Len() uint32 {
	return SeqLen(s.Seq, s.EndSeq)
}

// SACKBlock is a half-open selective-ACK range [Start, End).
type SACKBlock struct {
	Start uint32
	End   uint32
}

// Valid reports whether the block has a non-zero length shorter than 2^31.
func (b SACKBlock) Valid() bool {
	n := SeqLen(b.Start, b.End)
	return n != 0 && n < 1<<31
}

// RACKState is a snapshot of the RFC 8985 RACK variables.
type RACKState struct {
	XmitTS     time.Time
	EndSeq     uint32
	RTT        time.Duration
	ReoWnd     time.Duration
	ReoWndIncr int
	SRTT       time.Duration
	MinRTT     time.Duration
}

// TLPOutcome describes the fate of the most recent tail-loss probe.
type TLPOutcome uint8

const (
	// TLPNone means no probe is active or no outcome has been observed.
	TLPNone TLPOutcome = iota
	// TLPPending means a probe has been sent and is not yet resolved.
	TLPPending
	// TLPRepaired means an ACK (or SACK) covered tlp_high_seq after the
	// probe, so the tail loss was repaired.
	TLPRepaired
	// TLPSpurious means a DSACK proved that the original transmission had
	// arrived and the probe was unnecessary.
	TLPSpurious
	// TLPDuplicate means an ACK that did not cover tlp_high_seq arrived
	// after the probe.  Such an ACK is a duplicate and must not be used to
	// declare the probe lost.
	TLPDuplicate
)

func (o TLPOutcome) String() string {
	switch o {
	case TLPPending:
		return "pending"
	case TLPRepaired:
		return "repaired"
	case TLPSpurious:
		return "spurious"
	case TLPDuplicate:
		return "duplicate-ack"
	default:
		return "none"
	}
}

// Probe describes a tail-loss probe returned by OnTLPTimer or
// TailLossProbe.  Segment is the retransmitted tail segment and HighSeq is
// tlp_high_seq, the highest sequence number sent before the probe.
type Probe struct {
	Segment *Segment
	HighSeq uint32
	XmitTS  time.Time
	PTO     time.Duration
}

// Result reports the effects of one receiver-feedback event.
type Result struct {
	// Delivered contains segments (or segment fragments) newly delivered by
	// this event.
	Delivered []*Segment
	// Acked contains segments fully covered by the cumulative ACK and removed
	// from the scoreboard.
	Acked []*Segment
	// Lost contains segments newly declared lost by this event.
	Lost []*Segment
	// DSACK contains the duplicate-SACK blocks found in the event.
	DSACK []SACKBlock
	// Reordered is true when this event provided reordering evidence.
	Reordered bool
	// Spurious is true when this event proved a previous retransmission
	// spurious.
	Spurious bool
	// TLP reports a TLP state transition caused by this event.
	TLP TLPOutcome
}
