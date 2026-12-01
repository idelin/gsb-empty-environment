package h2state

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
		return "unknown"
	}
}

type Stream struct {
	ID    uint32
	state StreamState

	send window
	recv window

	// queued is the application-supplied DATA waiting for send credit.
	queued    []byte
	endStream bool

	prio Priority
	// reset is the error code pending in a RST_STREAM, when non-nil.
	reset *ErrorCode
}

func newStream(id uint32, initialWindow uint32) *Stream {
	return &Stream{
		ID:    id,
		state: StateOpen,
		send:  window{available: int64(initialWindow)},
		recv:  window{available: int64(DefaultWindowSize)},
		prio:  Priority{},
	}
}

func (st *Stream) State() StreamState   { return st.state }
func (st *Stream) SendWindow() int64    { return st.send.available }
func (st *Stream) RecvWindow() int64    { return st.recv.available }
func (st *Stream) Priority() Priority   { return st.prio }
func (st *Stream) PendingData() int     { return len(st.queued) }
func (st *Stream) WantsEndStream() bool { return st.endStream }

// canReceive is the RFC 9113 §5.1 matrix for frames initiated by the peer and
// carried on a stream identifier. Control frames on stream 0 are handled
// separately. CONTINUATION contiguity is enforced at the connection level.
func canReceive(state StreamState, frameType uint8, endStream bool) bool {
	switch frameType {
	case FrameRSTStream:
		return state != StateIdle
	case FrameHeaders:
		switch state {
		case StateOpen, StateHalfClosedLocal:
			return true
		case StateHalfClosedRemote, StateClosed:
			return false
		}
	case FrameData:
		return state == StateOpen || state == StateHalfClosedLocal
	case FrameWindowUpdate:
		// RFC 9113 5.1: WINDOW_UPDATE on a closed stream is a stream error
		// (RST_STREAM); the connection layer maps the rejection accordingly.
		return state == StateOpen || state == StateHalfClosedLocal || state == StateHalfClosedRemote
	case FramePriority, FrameContinuation:
		return state != StateIdle
	case FramePushPromise:
		return state == StateOpen || state == StateHalfClosedLocal
	}
	return false
}

// peerClosed reports whether receiving END_STREAM moves this stream to closed
// (true) or merely to half-closed-remote.
func (st *Stream) applyPeerEndStream() {
	switch st.state {
	case StateOpen:
		st.state = StateHalfClosedRemote
	case StateHalfClosedLocal:
		st.state = StateClosed
	}
}

func (st *Stream) applyLocalEndStream() {
	switch st.state {
	case StateOpen:
		st.state = StateHalfClosedLocal
	case StateHalfClosedRemote:
		st.state = StateClosed
	}
}

func (st *Stream) close(code ErrorCode) {
	st.state = StateClosed
	st.reset = &code
	st.queued = nil
}
