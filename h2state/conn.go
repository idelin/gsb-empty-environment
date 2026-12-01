package h2state

import (
	"errors"
	"io"
)

var (
	// ErrShuttingDown is returned when the endpoint refuses a new stream
	// because a GOAWAY has been sent or received.
	ErrShuttingDown = errors.New("h2state: connection is shutting down, new streams are refused")
	// ErrTooManyStreams is returned when the peer SETTINGS_MAX_CONCURRENT_STREAMS
	// limit would be exceeded.
	ErrTooManyStreams = errors.New("h2state: peer concurrent stream limit exceeded")
	// ErrStreamNotWritable is returned when DATA is queued on a stream that can
	// no longer carry data.
	ErrStreamNotWritable = errors.New("h2state: stream is not writable")
)

// Role selects which side of the HTTP/2 connection this endpoint represents.
type Role uint8

const (
	RoleClient Role = iota
	RoleServer
)

// Conn is a single HTTP/2 connection state machine. It operates on parsed
// frames and performs no I/O of its own beyond the optional ReadFrame helper;
// callers drive it through Process/Handle and serialize the frames returned by
// DrainPending/SendAvailable. It is not safe for concurrent use.
type Conn struct {
	role          Role
	localSettings Settings
	peerSettings  Settings

	streams   map[uint32]*Stream
	scheduler *Scheduler

	connSend window
	connRecv window

	nextLocalID     uint32
	lastPeerHeaders uint32
	lastPeerPush    uint32
	activeLocal     int
	activePeer      int

	inHeaders       bool
	headersStreamID uint32

	goawaySent         bool
	goawayReceived     bool
	goawayLastStreamID int64
	lastProcessedPeer  uint32

	pending []*RawFrame
}

func NewConn(role Role, local Settings) *Conn {
	c := &Conn{
		role:               role,
		localSettings:      local,
		peerSettings:       DefaultSettings(),
		streams:            make(map[uint32]*Stream),
		scheduler:          NewScheduler(),
		connSend:           window{available: DefaultWindowSize},
		connRecv:           window{available: DefaultWindowSize},
		goawayLastStreamID: -1,
	}
	if role == RoleClient {
		c.nextLocalID = 1
	} else {
		c.nextLocalID = 2
	}
	return c
}

func (c *Conn) Role() Role              { return c.role }
func (c *Conn) PeerSettings() Settings  { return c.peerSettings }
func (c *Conn) LocalSettings() Settings { return c.localSettings }
func (c *Conn) ConnSendWindow() int64   { return c.connSend.available }
func (c *Conn) ConnRecvWindow() int64   { return c.connRecv.available }
func (c *Conn) GoAwaySent() bool        { return c.goawaySent }
func (c *Conn) GoAwayReceived() bool    { return c.goawayReceived }

// GoAwayLastStreamID returns the last stream identifier advertised by the
// peer's GOAWAY, or -1 when no GOAWAY has been received.
func (c *Conn) GoAwayLastStreamID() int64 { return c.goawayLastStreamID }

func (c *Conn) Stream(id uint32) (*Stream, bool) {
	st, ok := c.streams[id]
	return st, ok
}

// ActiveStreams returns every stream that has not reached the closed state.
func (c *Conn) ActiveStreams() []*Stream {
	out := make([]*Stream, 0, len(c.streams))
	for _, st := range c.streams {
		if st.state != StateClosed {
			out = append(out, st)
		}
	}
	return out
}

func (c *Conn) Scheduler() *Scheduler { return c.scheduler }

func (c *Conn) isLocalID(id uint32) bool {
	if c.role == RoleClient {
		return id&1 == 1
	}
	return id&1 == 0
}

// Process reads one frame from r using the locally advertised MAX_FRAME_SIZE
// and runs it through the state machine. Mandatory response frames
// (RST_STREAM, GOAWAY, SETTINGS ACK, PING ACK) accumulate in the pending queue
// and must be emitted via DrainPending.
func (c *Conn) Process(r io.Reader) (*RawFrame, error) {
	f, err := ReadFrame(r, c.localSettings.MaxFrameSize)
	if err != nil {
		return nil, err
	}
	return f, c.Handle(f)
}

// Handle runs one already parsed frame through the state machine.
func (c *Conn) Handle(f *RawFrame) error {
	// A CONTINUATION is only legal as the continuation of an open header block.
	// Check this before generic frame validation so stream-0 CONTINUATION and
	// orphan CONTINUATION frames always surface as PROTOCOL_ERROR.
	if f.Type == FrameContinuation && !c.inHeaders {
		if f.StreamID == 0 {
			return c.failConn(ErrCodeProtocol, "CONTINUATION on stream 0")
		}
		return c.failConn(ErrCodeProtocol, "CONTINUATION without an open header block")
	}
	// RFC 9113 8.2.2: while a header block is incomplete the only legal frame
	// is a CONTINUATION on the same stream. Anything else, including frames on
	// stream 0, is a PROTOCOL_ERROR connection error.
	if c.inHeaders {
		if f.Type != FrameContinuation || f.StreamID != c.headersStreamID {
			return c.failConn(ErrCodeProtocol, "frame inserted before END_HEADERS")
		}
		if f.EndHeaders() {
			c.inHeaders = false
		}
		return nil
	}
	if err := c.validateFrame(f); err != nil {
		return c.adaptValidationError(err)
	}

	switch f.Type {
	case FrameData:
		return c.handleData(f)
	case FrameHeaders:
		return c.handleHeaders(f)
	case FrameRSTStream:
		return c.handleRSTStream(f)
	case FrameSettings:
		return c.handleSettings(f)
	case FrameWindowUpdate:
		return c.handleWindowUpdate(f)
	case FrameGoAway:
		return c.handleGoAway(f)
	case FramePing:
		c.pending = append(c.pending, PingFrame([8]byte(f.Payload), true))
		return nil
	case FramePushPromise:
		return c.handlePushPromise(f)
	case FramePriority:
		// RFC 9218 deprecates the HTTP/2 PRIORITY frame; validate but ignore.
		return nil
	case FramePriorityUpdate:
		return c.handlePriorityUpdate(f)
	default:
		// Unknown frame types are ignored per RFC 9113 5.5.
		return nil
	}
}

// adaptValidationError converts structural validation failures into the
// mandatory peer notification: stream errors emit RST_STREAM, connection
// errors emit GOAWAY.
func (c *Conn) adaptValidationError(err error) error {
	var se *StreamError
	if errors.As(err, &se) {
		if se.StreamID == 0 {
			return c.failConn(se.Code, se.Reason)
		}
		if st, ok := c.streams[se.StreamID]; ok {
			return c.failStream(st, se.Code, se.Reason)
		}
		c.pending = append(c.pending, RSTStreamFrame(se.StreamID, se.Code))
		c.markClosed(se.StreamID)
		return se
	}
	var ce *ConnectionError
	if errors.As(err, &ce) {
		return c.failConn(ce.Code, ce.Reason)
	}
	return err
}

func (c *Conn) markClosed(id uint32) {
	if st, ok := c.streams[id]; ok && st.state != StateClosed {
		st.state = StateClosed
		st.queued = nil
		c.countDeactivate(st)
		c.scheduler.Remove(id)
	}
}

func (c *Conn) countDeactivate(st *Stream) {
	if c.isLocalID(st.ID) {
		c.activeLocal--
		if c.activeLocal < 0 {
			c.activeLocal = 0
		}
	} else {
		c.activePeer--
		if c.activePeer < 0 {
			c.activePeer = 0
		}
	}
}

func (c *Conn) countActivate(id uint32) {
	if c.isLocalID(id) {
		c.activeLocal++
	} else {
		c.activePeer++
	}
}

func (c *Conn) validateFrame(f *RawFrame) error {
	switch f.Type {
	case FrameData:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "DATA on stream 0"}
		}
		return c.validatePadding(f)
	case FrameHeaders:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "HEADERS on stream 0"}
		}
		minLen := 5
		if f.Flags&FlagPriority != 0 {
			minLen += 5
		}
		if f.Padded() {
			minLen++
		}
		if len(f.Payload) < minLen {
			return &StreamError{StreamID: f.StreamID, Code: ErrCodeFrameSize, Reason: "HEADERS payload too short"}
		}
		return c.validatePadding(f)
	case FramePriority:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "PRIORITY on stream 0"}
		}
		if len(f.Payload) != 5 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "PRIORITY must be 5 bytes"}
		}
	case FrameRSTStream:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "RST_STREAM on stream 0"}
		}
		if len(f.Payload) != 4 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "RST_STREAM must be 4 bytes"}
		}
	case FrameSettings:
		if f.StreamID != 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "SETTINGS on a stream"}
		}
		if f.Ack() {
			if len(f.Payload) != 0 {
				return &ConnectionError{Code: ErrCodeFrameSize, Reason: "SETTINGS ACK must be empty"}
			}
		} else if len(f.Payload)%6 != 0 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "SETTINGS payload not a multiple of 6"}
		}
	case FramePushPromise:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "PUSH_PROMISE on stream 0"}
		}
		minLen := 4
		if f.Padded() {
			minLen++
		}
		if len(f.Payload) < minLen {
			return &StreamError{StreamID: f.StreamID, Code: ErrCodeFrameSize, Reason: "PUSH_PROMISE payload too short"}
		}
		return c.validatePadding(f)
	case FramePing:
		if f.StreamID != 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "PING on a stream"}
		}
		if len(f.Payload) != 8 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "PING must be 8 bytes"}
		}
	case FrameGoAway:
		if f.StreamID != 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "GOAWAY on a stream"}
		}
		if len(f.Payload) < 8 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "GOAWAY must be at least 8 bytes"}
		}
	case FrameWindowUpdate:
		if len(f.Payload) != 4 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "WINDOW_UPDATE must be 4 bytes"}
		}
		if f.WindowUpdateIncrement() == 0 {
			if f.StreamID == 0 {
				return &ConnectionError{Code: ErrCodeProtocol, Reason: "zero WINDOW_UPDATE increment"}
			}
			return &StreamError{StreamID: f.StreamID, Code: ErrCodeProtocol, Reason: "zero WINDOW_UPDATE increment"}
		}
	case FramePriorityUpdate:
		if f.StreamID != 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "PRIORITY_UPDATE on a stream"}
		}
		if len(f.Payload) < 4 {
			return &ConnectionError{Code: ErrCodeFrameSize, Reason: "PRIORITY_UPDATE too short"}
		}
	case FrameContinuation:
		if f.StreamID == 0 {
			return &ConnectionError{Code: ErrCodeProtocol, Reason: "CONTINUATION on stream 0"}
		}
	}
	return nil
}

func (c *Conn) validatePadding(f *RawFrame) error {
	if !f.Padded() || len(f.Payload) < 1 {
		return nil
	}
	padLen := int(f.Payload[0])
	if padLen >= len(f.Payload) {
		return &StreamError{StreamID: f.StreamID, Code: ErrCodeProtocol, Reason: "padding exceeds frame payload"}
	}
	return nil
}

func (c *Conn) handleData(f *RawFrame) error {
	st, ok := c.streams[f.StreamID]
	if !ok {
		return c.failConn(ErrCodeProtocol, "DATA on idle stream")
	}
	if !canReceive(st.state, FrameData, f.EndStream()) {
		return c.failStream(st, ErrCodeStreamClosed, "DATA in "+st.state.String()+" state")
	}
	content, err := f.DataContent()
	if err != nil {
		var se *StreamError
		if errors.As(err, &se) {
			return c.failStream(st, se.Code, se.Reason)
		}
		return c.failConn(ErrCodeProtocol, "malformed DATA padding")
	}
	// Stream-level flow control is enforced first; violations are stream errors.
	if err := st.recv.accountReceive(len(content)); err != nil {
		return c.failStream(st, ErrCodeFlowControl, "stream flow-control window exceeded")
	}
	if err := c.connRecv.accountReceive(len(content)); err != nil {
		return c.failConn(ErrCodeFlowControl, "connection flow-control window exceeded")
	}
	if f.EndStream() {
		st.applyPeerEndStream()
		if st.state == StateClosed {
			c.countDeactivate(st)
			c.scheduler.Remove(f.StreamID)
		}
	}
	c.lastProcessedPeer = f.StreamID
	return nil
}

func (c *Conn) handleHeaders(f *RawFrame) error {
	// Server endpoints receive odd identifiers, client endpoints even ones.
	wantOdd := c.role == RoleServer
	if (f.StreamID&1 == 1) != wantOdd {
		return c.failConn(ErrCodeProtocol, "stream identifier parity violation")
	}

	st, exists := c.streams[f.StreamID]
	if exists {
		if !canReceive(st.state, FrameHeaders, f.EndStream()) {
			return c.failStream(st, ErrCodeStreamClosed, "HEADERS in "+st.state.String()+" state")
		}
		// Trailer headers on an existing stream.
		if f.EndStream() {
			st.applyPeerEndStream()
			if st.state == StateClosed {
				c.countDeactivate(st)
				c.scheduler.Remove(f.StreamID)
			}
		}
		c.lastProcessedPeer = f.StreamID
		c.beginHeaderBlock(f)
		return nil
	}

	// Monotonic ordering only applies to newly initiated streams.
	if f.StreamID <= c.lastPeerHeaders {
		return c.failConn(ErrCodeProtocol, "stream identifier not strictly increasing")
	}
	if c.goawayReceived && int64(f.StreamID) > c.goawayLastStreamID {
		return c.failConn(ErrCodeProtocol, "peer initiated a stream after GOAWAY")
	}
	if uint32(c.activePeer) >= c.localSettings.MaxConcurrentStreams {
		return c.failStreamFor(f.StreamID, ErrCodeRefusedStream, "MAX_CONCURRENT_STREAMS exceeded")
	}

	c.lastPeerHeaders = f.StreamID
	st = newStream(f.StreamID, c.localSettings.InitialWindowSize)
	c.streams[f.StreamID] = st
	c.countActivate(f.StreamID)
	c.scheduler.Add(f.StreamID, Priority{}, false)
	if f.EndStream() {
		st.applyPeerEndStream()
		if st.state == StateClosed {
			c.countDeactivate(st)
			c.scheduler.Remove(f.StreamID)
		}
	}
	c.lastProcessedPeer = f.StreamID
	c.beginHeaderBlock(f)
	return nil
}

func (c *Conn) beginHeaderBlock(f *RawFrame) {
	if !f.EndHeaders() {
		c.inHeaders = true
		c.headersStreamID = f.StreamID
	}
}

func (c *Conn) handleRSTStream(f *RawFrame) error {
	st, ok := c.streams[f.StreamID]
	if !ok {
		return c.failConn(ErrCodeProtocol, "RST_STREAM on idle stream")
	}
	if !canReceive(st.state, FrameRSTStream, false) {
		return c.failConn(ErrCodeProtocol, "RST_STREAM in illegal state")
	}
	code := f.RSTStreamCode()
	st.close(code)
	c.countDeactivate(st)
	c.scheduler.Remove(f.StreamID)
	c.lastProcessedPeer = f.StreamID
	return nil
}

func (c *Conn) handleWindowUpdate(f *RawFrame) error {
	inc := f.WindowUpdateIncrement()
	if f.StreamID == 0 {
		if err := c.connSend.grantSend(inc); err != nil {
			var ce *ConnectionError
			if errors.As(err, &ce) {
				return c.failConn(ce.Code, ce.Reason)
			}
			return err
		}
		return nil
	}
	st, ok := c.streams[f.StreamID]
	if !ok {
		return c.failConn(ErrCodeProtocol, "WINDOW_UPDATE on idle stream")
	}
	if !canReceive(st.state, FrameWindowUpdate, false) {
		return c.failStream(st, ErrCodeStreamClosed, "WINDOW_UPDATE in "+st.state.String()+" state")
	}
	if err := st.send.grantSend(inc); err != nil {
		var ce *ConnectionError
		if errors.As(err, &ce) {
			return c.failConn(ce.Code, ce.Reason)
		}
		return err
	}
	return nil
}

func (c *Conn) handleSettings(f *RawFrame) error {
	if f.Ack() {
		return nil
	}
	// Validate every setting before applying any of them.
	for _, s := range f.SettingsPayload() {
		if code := validateSetting(s); code != ErrCodeNoError {
			return c.failConn(code, "invalid value for setting "+uintToStr(uint64(s.ID)))
		}
	}
	for _, s := range f.SettingsPayload() {
		if s.ID == SettingInitialWindowSize {
			delta := int64(s.Value) - int64(c.peerSettings.InitialWindowSize)
			for _, st := range c.streams {
				if st.state == StateIdle || st.state == StateClosed {
					continue
				}
				if err := st.send.adjustInitial(delta); err != nil {
					var ce *ConnectionError
					if errors.As(err, &ce) {
						return c.failConn(ce.Code, ce.Reason)
					}
					return err
				}
			}
		}
		c.peerSettings.apply(s.ID, s.Value)
	}
	c.pending = append(c.pending, SettingsFrame(true))
	return nil
}

func (c *Conn) handleGoAway(f *RawFrame) error {
	last, code, _ := f.GoAwayInfo()
	c.goawayReceived = true
	c.goawayLastStreamID = int64(last)
	_ = code
	return nil
}

func (c *Conn) handlePushPromise(f *RawFrame) error {
	if c.role != RoleClient {
		return c.failConn(ErrCodeProtocol, "PUSH_PROMISE sent by client role")
	}
	promised := readPromisedID(f)
	// Promised streams are server-initiated, hence even, and strictly
	// increasing across successive PUSH_PROMISE frames.
	if promised == 0 || promised&1 == 1 || promised <= c.lastPeerPush {
		return c.failConn(ErrCodeProtocol, "invalid PUSH_PROMISE stream identifier")
	}
	st, ok := c.streams[f.StreamID]
	if !ok || !canReceive(st.state, FramePushPromise, false) {
		return c.failConn(ErrCodeProtocol, "PUSH_PROMISE on invalid stream")
	}
	c.lastPeerPush = promised
	reserved := &Stream{ID: promised, state: StateReservedRemote, prio: Priority{}}
	reserved.recv.available = int64(c.localSettings.InitialWindowSize)
	c.streams[promised] = reserved
	c.countActivate(promised)
	c.beginHeaderBlock(f)
	return nil
}

func readPromisedID(f *RawFrame) uint32 {
	offset := 0
	if f.Padded() {
		offset = 1
	}
	if len(f.Payload) < offset+4 {
		return 0
	}
	return uint32(f.Payload[offset])<<24 | uint32(f.Payload[offset+1])<<16 |
		uint32(f.Payload[offset+2])<<8 | uint32(f.Payload[offset+3])
}

func (c *Conn) handlePriorityUpdate(f *RawFrame) error {
	prioritized, field := f.PriorityUpdateInfo()
	if prioritized == 0 {
		return c.failConn(ErrCodeProtocol, "PRIORITY_UPDATE for stream 0")
	}
	p, err := ParsePriorityField(field)
	if err != nil {
		var ce *ConnectionError
		if errors.As(err, &ce) {
			return c.failConn(ce.Code, ce.Reason)
		}
		return err
	}
	if st, ok := c.streams[prioritized]; ok && st.state != StateClosed {
		st.prio = p
		return c.scheduler.Update(prioritized, p)
	}
	return nil
}

// failStream implements RFC 9113 5.4.2: close the stream, queue RST_STREAM and
// report the typed StreamError to the caller.
func (c *Conn) failStream(st *Stream, code ErrorCode, reason string) error {
	st.close(code)
	c.countDeactivate(st)
	c.scheduler.Remove(st.ID)
	c.pending = append(c.pending, RSTStreamFrame(st.ID, code))
	return &StreamError{StreamID: st.ID, Code: code, Reason: reason}
}

// failStreamFor handles errors on identifiers that do not yet have stream
// state, while still emitting the mandatory RST_STREAM frame.
func (c *Conn) failStreamFor(id uint32, code ErrorCode, reason string) error {
	c.pending = append(c.pending, RSTStreamFrame(id, code))
	return &StreamError{StreamID: id, Code: code, Reason: reason}
}

// failConn implements RFC 9113 5.4.1: enter the draining state with a single
// GOAWAY frame and report the typed ConnectionError to the caller.
func (c *Conn) failConn(code ErrorCode, reason string) error {
	if !c.goawaySent {
		c.goawaySent = true
		c.pending = append(c.pending, GoAwayFrame(c.lastProcessedPeer, code, nil))
	}
	return &ConnectionError{Code: code, Reason: reason}
}
