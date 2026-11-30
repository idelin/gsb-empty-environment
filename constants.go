package quic

import (
	"errors"
	"time"
)

const (
	// Granularity is kGranularity from RFC 9002 Sections 6.1.1 and 6.2.1.
	Granularity = time.Millisecond

	// PacketThreshold is kPacketThreshold from RFC 9002 Section 6.1.1.
	PacketThreshold = 3

	// TimeThresholdNum/TimeThresholdDen encode kTimeThreshold = 9/8 from
	// RFC 9002 Section 6.1.1.
	TimeThresholdNum = 9
	TimeThresholdDen = 8

	// PersistentCongestionThreshold is kPersistentCongestionThreshold from
	// RFC 9002 Section 7.6.1.
	PersistentCongestionThreshold = 3

	// DefaultMaxDatagramSize is the assumed maximum UDP payload size used by
	// the congestion controller when no value is configured.
	DefaultMaxDatagramSize = 1200

	// DefaultMaxAckDelay is the default peer max_ack_delay (RFC 9000
	// Section 18.2) used for RTT adjustment and PTO computation.
	DefaultMaxAckDelay = 25 * time.Millisecond

	// DefaultInitialRTT is kInitialRtt from RFC 9002 Section 5.3.
	DefaultInitialRTT = 333 * time.Millisecond

	// DefaultProbesPerPTO is the number of probe packets a PTO expiry asks the
	// caller to send. RFC 9002 Section 6.2.2.1 permits one or two.
	DefaultProbesPerPTO = 2
)

const (
	// maxCwnd bounds the congestion window to keep the arithmetic below well
	// away from integer overflow.
	maxCwnd = 1 << 31

	// maxPTOPeriod bounds the exponentially backed-off PTO period.
	maxPTOPeriod time.Duration = 1 << 62

	// maxHistorySamples bounds the retained ACK/loss send-time history used
	// for persistent congestion detection.
	maxHistorySamples = 4096
)

// PacketNumber is a QUIC packet number. Packet numbers are scoped to a single
// packet number space.
type PacketNumber uint64

// SpaceID identifies one of the three QUIC packet number spaces.
type SpaceID uint8

const (
	// SpaceInitial is the Initial packet number space.
	SpaceInitial SpaceID = iota
	// SpaceHandshake is the Handshake packet number space.
	SpaceHandshake
	// SpaceApplication is the Application Data packet number space.
	SpaceApplication

	numSpaces
)

func (s SpaceID) valid() bool { return s < numSpaces }

// String implements fmt.Stringer.
func (s SpaceID) String() string {
	switch s {
	case SpaceInitial:
		return "initial"
	case SpaceHandshake:
		return "handshake"
	case SpaceApplication:
		return "application"
	default:
		return "unknown"
	}
}

// Errors returned by the package. Protocol violations detected while
// processing acknowledgments are reported as errors instead of panics so a
// transport can close the connection with a PROTOCOL_VIOLATION.
var (
	ErrUnknownSpace              = errors.New("quic: unknown packet number space")
	ErrSpaceDiscarded            = errors.New("quic: packet number space has been discarded")
	ErrPacketNumberNotIncreasing = errors.New("quic: packet number is not greater than the largest sent packet number")
	ErrInvalidPacketSize         = errors.New("quic: packet size must be positive")
	ErrInvalidECN                = errors.New("quic: invalid ECN codepoint")
	ErrInvalidAckFrame           = errors.New("quic: invalid ACK frame")
	ErrInvalidConfig             = errors.New("quic: invalid configuration")
	ErrNoTimer                   = errors.New("quic: no loss detection timer is armed")
	ErrTimerNotExpired           = errors.New("quic: loss detection timer has not expired")
)
