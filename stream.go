package http2

import "fmt"

// StreamState is one of the seven states defined by RFC 9113 Section 5.1.
type StreamState uint8

const (
	StateIdle StreamState = iota
	StateReservedLocal
	StateReservedRemote
	StateOpen
	StateHalfClosedLocal
	StateHalfClosedRemote
	StateClosed
)

// Aliases with a State prefix are also provided for readability.
const (
	Idle             = StateIdle
	ReservedLocal    = StateReservedLocal
	ReservedRemote   = StateReservedRemote
	Open             = StateOpen
	HalfClosedLocal  = StateHalfClosedLocal
	HalfClosedRemote = StateHalfClosedRemote
	Closed           = StateClosed
)

func (s StreamState) String() string {
	switch s {
	case StateIdle:
		return "idle"
	case StateReservedLocal:
		return "reserved (local)"
	case StateReservedRemote:
		return "reserved (remote)"
	case StateOpen:
		return "open"
	case StateHalfClosedLocal:
		return "half-closed (local)"
	case StateHalfClosedRemote:
		return "half-closed (remote)"
	case StateClosed:
		return "closed"
	default:
		return fmt.Sprintf("StreamState(%d)", uint8(s))
	}
}

// CanSend reports whether application DATA or HEADERS may be sent in state s.
func (s StreamState) CanSend() bool {
	return s == StateOpen || s == StateHalfClosedRemote
}

// CanReceive reports whether application DATA or HEADERS may be received in
// state s.
func (s StreamState) CanReceive() bool {
	return s == StateOpen || s == StateHalfClosedLocal
}

// Stream is the state of one HTTP/2 stream.
type Stream struct {
	id    uint32
	conn  *Conn
	state StreamState

	// Flow-control windows are signed because SETTINGS_INITIAL_WINDOW_SIZE
	// changes can legally drive a stream's send window below zero. int64
	// avoids intermediate overflow when applying setting deltas.
	sendWindow    int64
	receiveWindow int64

	endStreamSent     bool
	endStreamReceived bool
	resetSent         bool
	resetReceived     bool
	closedByLocalRST  bool
	resetTolerance    int
}

// ID returns the stream identifier.
func (s *Stream) ID() uint32 {
	if s == nil {
		return 0
	}
	return s.id
}

// State returns the current stream state.
func (s *Stream) State() StreamState {
	if s == nil {
		return StateClosed
	}
	return s.state
}

// SendWindow returns the number of bytes this endpoint may send on the stream.
// A negative value means sending DATA is frozen until WINDOW_UPDATE increases
// the window to a non-negative value.
func (s *Stream) SendWindow() int64 {
	if s == nil {
		return 0
	}
	return s.sendWindow
}

// ReceiveWindow returns the remaining receive flow-control window.
func (s *Stream) ReceiveWindow() int64 {
	if s == nil {
		return 0
	}
	return s.receiveWindow
}

// EndStreamSent reports whether this endpoint has sent END_STREAM.
func (s *Stream) EndStreamSent() bool {
	return s != nil && s.endStreamSent
}

// EndStreamReceived reports whether the peer has sent END_STREAM.
func (s *Stream) EndStreamReceived() bool {
	return s != nil && s.endStreamReceived
}

// ResetSent reports whether this endpoint has sent RST_STREAM.
func (s *Stream) ResetSent() bool {
	return s != nil && s.resetSent
}

// ResetReceived reports whether the peer has sent RST_STREAM.
func (s *Stream) ResetReceived() bool {
	return s != nil && s.resetReceived
}

// Conn returns the connection that owns the stream.
func (s *Stream) Conn() *Conn {
	if s == nil {
		return nil
	}
	return s.conn
}

func (s *Stream) setState(next StreamState) {
	s.state = next
}

func (s *Stream) closeLocal() {
	switch s.state {
	case StateOpen:
		s.setState(StateHalfClosedLocal)
	case StateHalfClosedRemote:
		s.setState(StateClosed)
	case StateReservedRemote:
		s.setState(StateHalfClosedLocal)
	default:
		s.setState(StateClosed)
	}
}

func (s *Stream) closeRemote() {
	switch s.state {
	case StateOpen:
		s.setState(StateHalfClosedRemote)
	case StateHalfClosedLocal:
		s.setState(StateClosed)
	case StateReservedLocal:
		s.setState(StateHalfClosedRemote)
	default:
		s.setState(StateClosed)
	}
}

func (s *Stream) closeByLocalReset() {
	s.resetSent = true
	s.closedByLocalRST = true
	s.resetTolerance = s.conn.resetToleranceFrames
	s.setState(StateClosed)
}

func (s *Stream) closeByRemoteReset() {
	s.resetReceived = true
	s.setState(StateClosed)
}

// tolerateInFlight reports whether an inbound frame on a locally reset stream
// should be discarded rather than reported as STREAM_CLOSED. RFC 9113 allows
// frames already in flight when RST_STREAM was sent to be discarded; a bounded
// allowance prevents an unbounded stream of frames on an abandoned stream.
func (s *Stream) tolerateInFlight() bool {
	if s == nil || !s.closedByLocalRST || s.resetTolerance <= 0 {
		return false
	}
	s.resetTolerance--
	return true
}
