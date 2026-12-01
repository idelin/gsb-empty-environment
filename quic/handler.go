package quic

import (
	"errors"

	"prescreen.local/ps-b942e73690/clock"
)

// CongestionController is the narrow surface the loss detector needs from a
// congestion controller (implemented by bbrv2.Controller). Keeping the
// interface here avoids an import cycle: bbrv2 imports nothing from quic.
//
// All byte counters are plain integers and all rates bytes per second; time
// is always expressed through the injected clock.
type CongestionController interface {
	// OnSent records that n bytes became in flight at time now.
	OnSent(now clock.Time, n int)
	// OnAcked records delivery of n acked bytes. rate is the delivery-rate
	// sample computed for this ACK (bytes/sec; 0 if unavailable).
	OnAcked(now clock.Time, n int, rate int64)
	// OnLost records n bytes declared lost by the loss detector.
	OnLost(now clock.Time, n int)
	// OnECN records ce newly observed ECN-CE marks and the number of
	// newly acknowledged packets they were observed over.
	OnECN(now clock.Time, ce, ackedPackets int)
	// OnDiscarded removes n in-flight bytes without treating them as a loss
	// (packet number space discarded per RFC 9002 Section 6.4).
	OnDiscarded(n int)
	// CanSend reports whether bytes may be sent under the current cwnd.
	CanSend() bool
	// AvailableWindow returns cwnd minus bytes currently in flight.
	AvailableWindow() int
}

// SentPacket is the per-packet bookkeeping entry of RFC 9002 Appendix A.
type SentPacket struct {
	PacketNumber uint64
	Size         int
	SendTime     clock.Time
	// AckEliciting is false for probe-only packets such as ACKs.
	AckEliciting bool
	// InFlight marks packets that count toward bytes_in_flight (RFC 9002
	// Section 2: ACK frames and other non-probing packets are not in flight).
	InFlight bool
	// Delivered is the running delivered-bytes snapshot used for delivery-rate
	// (BBR "RS") sampling.
	Delivered int
	// DeliveredTime is the time the Delivered snapshot was taken.
	DeliveredTime clock.Time
	// IsRetransmittable mirrors RFC A.4's flag; currently equal to
	// AckEliciting for the frames this stack emits.
	IsRetransmittable bool
	// ECT0/ECT1/CE record the ECN codepoints the packet was sent with.
	ECT0 bool
	ECT1 bool
	CE   bool
}

// Config parameterizes a SentPacketHandler. Zero values select RFC defaults.
type Config struct {
	// MaxAckDelay is the peer's max_ack_delay transport parameter (default
	// 25 ms per RFC 9002).
	MaxAckDelay clock.Duration
	// InitialRTT seeds the RTT estimator (default 333 ms).
	InitialRTT clock.Duration
	// PacketThreshold overrides the kPacketThreshold (default 3).
	PacketThreshold int
	// TimeThresholdNum/TimeThresholdDen override the 9/8 time threshold.
	TimeThresholdNum, TimeThresholdDen int
	// MaxUDPPayloadSize bounds the minimum congestion window in packets.
	MaxUDPPayloadSize int
	// MinCongestionWindowPackets is the kMinimumWindow (default 2).
	MinCongestionWindowPackets int

	// OnRTTSample, when set, is invoked after every successful RTT
	// measurement with the raw latest_rtt sample. A BBRv2 controller wires
	// bbrv2.Controller.ObserveRTT here so its min_rtt filter stays current.
	OnRTTSample func(now clock.Time, latestRTT clock.Duration)
}

func (c *Config) withDefaults() {
	if c.MaxAckDelay == 0 {
		c.MaxAckDelay = clock.Milliseconds(25)
	}
	if c.PacketThreshold == 0 {
		c.PacketThreshold = 3
	}
	if c.TimeThresholdNum == 0 {
		c.TimeThresholdNum = 9
	}
	if c.TimeThresholdDen == 0 {
		c.TimeThresholdDen = 8
	}
	if c.MaxUDPPayloadSize == 0 {
		c.MaxUDPPayloadSize = 1200
	}
	if c.MinCongestionWindowPackets == 0 {
		c.MinCongestionWindowPackets = 2
	}
}

// packetSpace holds the per-space state of RFC 9002 Section 6.
type packetSpace struct {
	history []*SentPacket // kept sorted by increasing packet number
	// largestAcked is the highest packet number acknowledged in this space.
	largestAcked uint64
	haveAcked    bool
	// ackElicitingInFlight counts ack-eliciting packets still outstanding.
	ackElicitingInFlight int
	// lastAckElicitingTime/SentPkt track the PTO arming inputs.
	lastAckElicitingTime clock.Time
	lastAckElicitingPkt  *SentPacket
	// ptoCount backs the exponential PTO backoff (per space, RFC A.8).
	ptoCount int
}

func (s *packetSpace) indexOf(pn uint64) int {
	// Binary search; history is sorted ascending.
	lo, hi := 0, len(s.history)
	for lo < hi {
		mid := (lo + hi) / 2
		if s.history[mid].PacketNumber < pn {
			lo = mid + 1
		} else {
			hi = mid
		}
	}
	return lo
}

// AlarmKind distinguishes the two roles of the single loss-detection timer.
type AlarmKind int

const (
	AlarmNone AlarmKind = iota
	AlarmLoss
	AlarmPTO
)

// Handler is the importable loss-detection / PTO engine. One Handler owns the
// three packet number spaces and one RTT estimator, exactly as modeled by
// RFC 9002 Appendix A.
type Handler struct {
	cfg   Config
	clock clock.Clock
	rtt   *RTTStats
	cc    CongestionController

	spaces [3]packetSpace

	// bytesInFlight is the sum across all spaces.
	bytesInFlight int
	// totalDelivered/totalDeliveredTime implement the delivery-rate
	// bookkeeping of the BBR "rate sample" machinery.
	totalDelivered     int
	totalDeliveredTime clock.Time

	// handshakeConfirmed controls the Initial/Handshake PTO doubling rule.
	handshakeConfirmed bool
	// peerAwaitingAddressValidation tracks the server-side anti-amplification
	// state; a real stack sets it until the first valid datagram is received.
	peerAwaitingAddressValidation bool

	alarmKind AlarmKind
	alarmTime clock.Time
	alarmSet  bool

	// ecn holds the most recently observed per-space ECN counters so that
	// deltas (never absolute values) are fed to the controller.
	ecn [3]ECNCounts

	// Observability hooks, optional.
	OnLost  func(now clock.Time, p *SentPacket, space Space)
	OnAcked func(now clock.Time, p *SentPacket, space Space)
	OnPTO   func(now clock.Time, space Space, backoff int)
}

// NewHandler constructs a Handler. cc may be nil if the caller only needs
// loss detection, but normally a bbrv2.Controller is supplied.
func NewHandler(c clock.Clock, cc CongestionController, cfg Config) *Handler {
	cfg.withDefaults()
	h := &Handler{
		cfg:   cfg,
		clock: c,
		cc:    cc,
		rtt:   NewRTTStatsWithInitial(cfg.InitialRTT),
	}
	h.rtt.SetMaxAckDelay(cfg.MaxAckDelay)
	return h
}

// RTT exposes the RTT estimator for inspection or external pacing use.
func (h *Handler) RTT() *RTTStats { return h.rtt }

// Config exposes the handler configuration so callers can attach hooks such
// as OnRTTSample after construction.
func (h *Handler) Config() *Config { return &h.cfg }

// BytesInFlight returns total bytes counted as in flight across spaces.
func (h *Handler) BytesInFlight() int { return h.bytesInFlight }

// CanSend delegates to the congestion controller when one is present.
func (h *Handler) CanSend() bool {
	if h.cc == nil {
		return true
	}
	return h.cc.CanSend()
}

// AvailableWindow returns the current congestion-window headroom.
func (h *Handler) AvailableWindow() int {
	if h.cc == nil {
		return 1 << 30
	}
	return h.cc.AvailableWindow()
}

var (
	// ErrUnknownSpace is returned when a space index outside the three RFC
	// spaces is supplied.
	ErrUnknownSpace = errors.New("quic: unknown packet number space")
	// ErrECNRegression is returned when ECN counters move backwards, which is
	// a protocol error (RFC 9000 Section 19.3).
	ErrECNRegression = errors.New("quic: ECN counters decreased")
	// ErrPacketNumberRegression is returned when a sent packet number is not
	// strictly greater than the previous one in the same space.
	ErrPacketNumberRegression = errors.New("quic: packet numbers must increase")
)
