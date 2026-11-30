package http2

import (
	"bytes"
	"fmt"
)

const (
	// DefaultInitialWindowSize is the HTTP/2 initial flow-control window size.
	DefaultInitialWindowSize = 65535
	// MaxWindowSize is the largest permitted flow-control window,
	// 2^31 - 1.
	MaxWindowSize = 1<<31 - 1
)

// Role identifies which endpoint this state machine represents.
type Role uint8

const (
	RoleClient Role = iota + 1
	RoleServer
)

// Common role aliases.
const (
	ClientRole = RoleClient
	ServerRole = RoleServer
)

// IsClient reports whether r is the client role.
func (r Role) IsClient() bool { return r == RoleClient }

// IsServer reports whether r is the server role.
func (r Role) IsServer() bool { return r == RoleServer }

// LocalParity returns 1 for client-local streams (odd) and 0 for
// server-local streams (even).
func (r Role) LocalParity() uint8 {
	if r == RoleServer {
		return 0
	}
	return 1
}

// PeerParity returns the parity of streams initiated by the peer.
func (r Role) PeerParity() uint8 {
	return 1 - r.LocalParity()
}

// HeaderBlock is a complete header block assembled from HEADERS,
// PUSH_PROMISE, and CONTINUATION fragments. It is not HPACK-decoded.
type HeaderBlock struct {
	StreamID         uint32
	PromisedStreamID uint32
	IsPush           bool
	EndStream        bool
	Fragments        []byte
}

// Bytes returns the complete encoded header block.
func (h HeaderBlock) Bytes() []byte {
	return h.Fragments
}

// Config configures a Conn.
type Config struct {
	Role                   Role
	SendInitialWindow      int64
	ReceiveInitialWindow   int64
	ConnectionSendWindow   int64
	ConnectionRecvWindow   int64
	ResetInFlightTolerance int
	OnHeaderBlock          func(HeaderBlock)
	OnData                 func(streamID uint32, data []byte, endStream bool)
	OnSettings             func(settings []Setting)
}

// Option configures a Conn.
type Option func(*Config)

// WithSendInitialWindowSize sets the peer's initial stream send window. It is
// primarily useful before a SETTINGS frame has been received.
func WithSendInitialWindowSize(size uint32) Option {
	return func(cfg *Config) {
		cfg.SendInitialWindow = int64(size)
	}
}

// WithReceiveInitialWindowSize sets this endpoint's advertised initial receive
// window for stream creation.
func WithReceiveInitialWindowSize(size uint32) Option {
	return func(cfg *Config) {
		cfg.ReceiveInitialWindow = int64(size)
	}
}

// WithConnectionSendWindow sets the initial connection-level send window.
func WithConnectionSendWindow(size uint32) Option {
	return func(cfg *Config) {
		cfg.ConnectionSendWindow = int64(size)
	}
}

// WithConnectionReceiveWindow sets the initial connection-level receive
// window.
func WithConnectionReceiveWindow(size uint32) Option {
	return func(cfg *Config) {
		cfg.ConnectionRecvWindow = int64(size)
	}
}

// WithResetInFlightTolerance sets how many inbound frames on a locally reset
// stream are discarded while they may still be in flight. Zero disables the
// tolerance.
func WithResetInFlightTolerance(frames int) Option {
	return func(cfg *Config) {
		cfg.ResetInFlightTolerance = frames
	}
}

// WithHeaderBlockHandler installs a callback invoked for each complete header
// block.
func WithHeaderBlockHandler(fn func(HeaderBlock)) Option {
	return func(cfg *Config) {
		cfg.OnHeaderBlock = fn
	}
}

// WithDataHandler installs a callback invoked for accepted DATA payloads.
func WithDataHandler(fn func(uint32, []byte, bool)) Option {
	return func(cfg *Config) {
		cfg.OnData = fn
	}
}

// WithSettingsHandler installs a callback invoked after non-ACK SETTINGS are
// applied.
func WithSettingsHandler(fn func([]Setting)) Option {
	return func(cfg *Config) {
		cfg.OnSettings = fn
	}
}

func defaultConfig(role Role) Config {
	return Config{
		Role:                   role,
		SendInitialWindow:      DefaultInitialWindowSize,
		ReceiveInitialWindow:   DefaultInitialWindowSize,
		ConnectionSendWindow:   DefaultInitialWindowSize,
		ConnectionRecvWindow:   DefaultInitialWindowSize,
		ResetInFlightTolerance: 16,
	}
}

func (cfg *Config) normalize() {
	if cfg.Role != RoleClient && cfg.Role != RoleServer {
		cfg.Role = RoleClient
	}
	if cfg.SendInitialWindow < 0 || cfg.SendInitialWindow > MaxWindowSize {
		cfg.SendInitialWindow = DefaultInitialWindowSize
	}
	if cfg.ReceiveInitialWindow < 0 || cfg.ReceiveInitialWindow > MaxWindowSize {
		cfg.ReceiveInitialWindow = DefaultInitialWindowSize
	}
	if cfg.ConnectionSendWindow < 0 || cfg.ConnectionSendWindow > MaxWindowSize {
		cfg.ConnectionSendWindow = DefaultInitialWindowSize
	}
	if cfg.ConnectionRecvWindow < 0 || cfg.ConnectionRecvWindow > MaxWindowSize {
		cfg.ConnectionRecvWindow = DefaultInitialWindowSize
	}
	if cfg.ResetInFlightTolerance < 0 {
		cfg.ResetInFlightTolerance = 0
	}
}

type pendingHeaderBlock struct {
	block   HeaderBlock
	discard bool
}

type pendingSendHeaderBlock struct {
	streamID         uint32
	promisedStreamID uint32
	isPush           bool
}

// Conn is an RFC 9113 connection and stream state machine.
//
// A Conn processes one direction of received frames (the peer-to-local
// direction) while also providing local stream operations and flow-control
// accounting. It is not safe for concurrent use.
type Conn struct {
	role Role
	cfg  Config

	streams map[uint32]*Stream

	lastLocalStreamID uint32
	lastPeerStreamID  uint32

	connectionSendWindow int64
	connectionRecvWindow int64
	peerInitialWindow    int64
	localInitialWindow   int64

	headerBlock     *pendingHeaderBlock
	sendHeaderBlock *pendingSendHeaderBlock
	headerBlocks    []HeaderBlock

	goAwayReceived       bool
	peerGoAwayLastID     uint32
	goAwaySent           bool
	localGoAwayLastID    uint32
	resetToleranceFrames int

	terminalErr *Error
}

// NewConn creates a connection state machine. If role is not RoleClient or
// RoleServer, RoleClient is used.
func NewConn(role Role, opts ...Option) *Conn {
	cfg := defaultConfig(role)
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	cfg.normalize()
	return newConn(cfg)
}

// NewConnection is an alias for NewConn.
func NewConnection(role Role, opts ...Option) *Conn {
	return NewConn(role, opts...)
}

// New creates a connection from role and options.
func New(role Role, opts ...Option) *Conn {
	return NewConn(role, opts...)
}

// NewClientConn creates a client-side connection.
func NewClientConn(opts ...Option) *Conn {
	return NewConn(RoleClient, opts...)
}

// NewServerConn creates a server-side connection.
func NewServerConn(opts ...Option) *Conn {
	return NewConn(RoleServer, opts...)
}

// NewClientConnection is an alias for NewClientConn.
func NewClientConnection(opts ...Option) *Conn {
	return NewClientConn(opts...)
}

// NewServerConnection is an alias for NewServerConn.
func NewServerConnection(opts ...Option) *Conn {
	return NewServerConn(opts...)
}

// NewWithConfig creates a connection from an explicit Config.
func NewWithConfig(cfg Config) *Conn {
	base := defaultConfig(cfg.Role)
	if cfg.SendInitialWindow != 0 {
		base.SendInitialWindow = cfg.SendInitialWindow
	}
	if cfg.ReceiveInitialWindow != 0 {
		base.ReceiveInitialWindow = cfg.ReceiveInitialWindow
	}
	if cfg.ConnectionSendWindow != 0 {
		base.ConnectionSendWindow = cfg.ConnectionSendWindow
	}
	if cfg.ConnectionRecvWindow != 0 {
		base.ConnectionRecvWindow = cfg.ConnectionRecvWindow
	}
	if cfg.ResetInFlightTolerance != 0 {
		base.ResetInFlightTolerance = cfg.ResetInFlightTolerance
	}
	base.OnHeaderBlock = cfg.OnHeaderBlock
	base.OnData = cfg.OnData
	base.OnSettings = cfg.OnSettings
	base.normalize()
	return newConn(base)
}

func newConn(cfg Config) *Conn {
	return &Conn{
		role:                 cfg.Role,
		cfg:                  cfg,
		streams:              make(map[uint32]*Stream),
		connectionSendWindow: cfg.ConnectionSendWindow,
		connectionRecvWindow: cfg.ConnectionRecvWindow,
		peerInitialWindow:    cfg.SendInitialWindow,
		localInitialWindow:   cfg.ReceiveInitialWindow,
		resetToleranceFrames: cfg.ResetInFlightTolerance,
	}
}

// Role returns the endpoint role.
func (c *Conn) Role() Role { return c.role }

// Config returns a copy of the connection configuration.
func (c *Conn) Config() Config { return c.cfg }

// Err returns the terminal connection error, if any.
func (c *Conn) Err() error {
	if c.terminalErr == nil {
		return nil
	}
	return c.terminalErr
}

// ConnectionSendWindow returns the connection-level send window. Changes to
// SETTINGS_INITIAL_WINDOW_SIZE do not affect this value.
func (c *Conn) ConnectionSendWindow() int64 { return c.connectionSendWindow }

// ConnectionReceiveWindow returns the connection-level receive window.
func (c *Conn) ConnectionReceiveWindow() int64 { return c.connectionRecvWindow }

// SendWindow is an alias for ConnectionSendWindow.
func (c *Conn) SendWindow() int64 { return c.connectionSendWindow }

// ReceiveWindow is an alias for ConnectionReceiveWindow.
func (c *Conn) ReceiveWindow() int64 { return c.connectionRecvWindow }

// PeerInitialWindowSize returns the most recently applied peer
// SETTINGS_INITIAL_WINDOW_SIZE.
func (c *Conn) PeerInitialWindowSize() int64 { return c.peerInitialWindow }

// LastLocalStreamID returns the highest locally opened or reserved stream ID.
func (c *Conn) LastLocalStreamID() uint32 { return c.lastLocalStreamID }

// LastPeerStreamID returns the highest peer-opened or peer-reserved stream ID.
func (c *Conn) LastPeerStreamID() uint32 { return c.lastPeerStreamID }

// GoAwayReceived reports whether the peer has sent GOAWAY.
func (c *Conn) GoAwayReceived() bool { return c.goAwayReceived }

// PeerGoAwayLastStreamID returns the last stream ID from the most recent
// received GOAWAY.
func (c *Conn) PeerGoAwayLastStreamID() uint32 { return c.peerGoAwayLastID }

// GoAwaySent reports whether this endpoint has sent GOAWAY.
func (c *Conn) GoAwaySent() bool { return c.goAwaySent }

// LocalGoAwayLastStreamID returns the last stream ID from the most recent sent
// GOAWAY.
func (c *Conn) LocalGoAwayLastStreamID() uint32 { return c.localGoAwayLastID }

// Stream returns the stored stream if it has ever been opened or reserved.
// For a stream that was implicitly closed by a higher-numbered stream in the
// same direction, Stream returns a read-only snapshot with state closed.
func (c *Conn) Stream(streamID uint32) *Stream {
	if stream := c.streams[streamID]; stream != nil {
		return stream
	}
	if c.IsImplicitlyClosed(streamID) {
		return &Stream{
			id:    streamID,
			conn:  c,
			state: StateClosed,
		}
	}
	return nil
}

// GetStream is an alias for Stream.
func (c *Conn) GetStream(streamID uint32) *Stream {
	return c.Stream(streamID)
}

// Streams returns a snapshot of all currently tracked streams.
func (c *Conn) Streams() map[uint32]*Stream {
	out := make(map[uint32]*Stream, len(c.streams))
	for id, stream := range c.streams {
		out[id] = stream
	}
	return out
}

// StreamState returns the state of a stream, including the conceptual closed
// state of a stream that was implicitly closed by a higher-numbered stream in
// the same direction.
func (c *Conn) StreamState(streamID uint32) StreamState {
	if streamID == 0 {
		return StateIdle
	}
	if stream := c.streams[streamID]; stream != nil {
		return stream.state
	}
	if c.isLocalStreamID(streamID) {
		if streamID <= c.lastLocalStreamID {
			return StateClosed
		}
		return StateIdle
	}
	if streamID <= c.lastPeerStreamID {
		return StateClosed
	}
	return StateIdle
}

// IsImplicitlyClosed reports whether streamID is in the conceptual closed
// state because a higher-numbered stream in the same direction was used.
func (c *Conn) IsImplicitlyClosed(streamID uint32) bool {
	if streamID == 0 || c.streams[streamID] != nil {
		return false
	}
	if c.isLocalStreamID(streamID) {
		return streamID <= c.lastLocalStreamID
	}
	return streamID <= c.lastPeerStreamID
}

// TakeHeaderBlocks returns all complete header blocks assembled since the last
// call and clears the internal queue.
func (c *Conn) TakeHeaderBlocks() []HeaderBlock {
	out := c.headerBlocks
	c.headerBlocks = nil
	return out
}

// PendingHeaderBlock reports whether a fragmented inbound header block is
// awaiting CONTINUATION frames.
func (c *Conn) PendingHeaderBlock() bool {
	return c.headerBlock != nil
}

func (c *Conn) isLocalStreamID(streamID uint32) bool {
	return uint8(streamID&1) == c.role.LocalParity()
}

func (c *Conn) isPeerStreamID(streamID uint32) bool {
	return uint8(streamID&1) == c.role.PeerParity()
}

func (c *Conn) newStream(streamID uint32, state StreamState) *Stream {
	stream := &Stream{
		id:            streamID,
		conn:          c,
		state:         state,
		sendWindow:    c.peerInitialWindow,
		receiveWindow: c.localInitialWindow,
	}
	c.streams[streamID] = stream
	return stream
}

func (c *Conn) closeStream(streamID uint32) {
	if stream := c.streams[streamID]; stream != nil {
		stream.setState(StateClosed)
	}
}

func (c *Conn) checkNoPendingSendHeaderBlock() error {
	if c.sendHeaderBlock == nil {
		return nil
	}
	return NewConnectionError(
		ErrCodeProtocol,
		"outbound HEADERS for stream %d awaits CONTINUATION",
		c.sendHeaderBlock.streamID,
	)
}

func (c *Conn) connectionError(code ErrorCode, format string, args ...any) error {
	err := NewConnectionError(code, format, args...)
	c.terminalErr = err
	return err
}

func (c *Conn) streamError(streamID uint32, code ErrorCode, format string, args ...any) error {
	if stream := c.streams[streamID]; stream != nil && stream.state != StateClosed {
		stream.setState(StateClosed)
	}
	return NewStreamError(streamID, code, format, args...)
}

func (c *Conn) effectiveInboundGoAwayLimit() (uint32, bool) {
	limit := ^uint32(0)
	set := false
	if c.goAwayReceived {
		limit = c.peerGoAwayLastID
		set = true
	}
	if c.goAwaySent && (!set || c.localGoAwayLastID < limit) {
		limit = c.localGoAwayLastID
		set = true
	}
	return limit, set
}

func (c *Conn) effectiveOutboundGoAwayLimit() (uint32, bool) {
	limit := ^uint32(0)
	set := false
	if c.goAwayReceived {
		limit = c.peerGoAwayLastID
		set = true
	}
	if c.goAwaySent && (!set || c.localGoAwayLastID < limit) {
		limit = c.localGoAwayLastID
		set = true
	}
	return limit, set
}

// ProcessFrame validates and applies one received frame. It returns nil for
// accepted or ignorable frames, a *Error with ScopeStream for stream errors,
// and a *Error with ScopeConnection for connection errors. A connection error
// is terminal and is returned by all subsequent calls.
func (c *Conn) ProcessFrame(frame Frame) error {
	if c.terminalErr != nil {
		return c.terminalErr
	}

	if c.headerBlock != nil {
		if frame.Type != FrameContinuation {
			return c.connectionError(
				ErrCodeProtocol,
				"expected CONTINUATION for stream %d, got frame type 0x%x",
				c.headerBlock.block.StreamID, uint8(frame.Type),
			)
		}
		return c.processContinuation(frame)
	}
	if frame.Type == FrameContinuation {
		return c.connectionError(ErrCodeProtocol, "CONTINUATION without an open header block")
	}

	switch frame.Type {
	case FrameData:
		return c.processData(frame)
	case FrameHeaders:
		return c.processHeaders(frame)
	case FramePriority:
		return c.processPriority(frame)
	case FrameRSTStream:
		return c.processRSTStream(frame)
	case FrameSettings:
		return c.processSettings(frame)
	case FramePushPromise:
		return c.processPushPromise(frame)
	case FramePing:
		return c.processPing(frame)
	case FrameGoAway:
		return c.processGoAway(frame)
	case FrameWindowUpdate:
		return c.processWindowUpdate(frame)
	default:
		// RFC 9113 Section 4.1: unknown frame types are ignored.
		return nil
	}
}

// ReceiveFrame is an alias for ProcessFrame.
func (c *Conn) ReceiveFrame(frame Frame) error { return c.ProcessFrame(frame) }

// HandleFrame is an alias for ProcessFrame.
func (c *Conn) HandleFrame(frame Frame) error { return c.ProcessFrame(frame) }

// Process is an alias for ProcessFrame.
func (c *Conn) Process(frame Frame) error { return c.ProcessFrame(frame) }

func (c *Conn) processContinuation(frame Frame) error {
	pending := c.headerBlock
	if frame.StreamID != pending.block.StreamID {
		return c.connectionError(
			ErrCodeProtocol,
			"CONTINUATION for stream %d while stream %d header block is open",
			frame.StreamID, pending.block.StreamID,
		)
	}
	pending.block.Fragments = append(pending.block.Fragments, frame.headerBlockFragment()...)
	if !frame.Flags.Has(FlagEndHeaders) {
		return nil
	}
	c.headerBlock = nil
	if !pending.discard {
		c.completeHeaderBlock(pending.block)
	}
	return nil
}

func (c *Conn) completeHeaderBlock(block HeaderBlock) {
	c.headerBlocks = append(c.headerBlocks, block)
	if c.cfg.OnHeaderBlock != nil {
		c.cfg.OnHeaderBlock(block)
	}
}

func (c *Conn) processHeaders(frame Frame) error {
	if frame.StreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "HEADERS frame with stream ID 0")
	}

	stream := c.streams[frame.StreamID]
	if stream == nil {
		state := c.StreamState(frame.StreamID)
		switch state {
		case StateClosed:
			return c.connectionError(
				ErrCodeProtocol,
				"HEADERS attempted to establish non-increasing stream %d",
				frame.StreamID,
			)
		case StateIdle:
			if !c.isPeerStreamID(frame.StreamID) {
				return c.connectionError(
					ErrCodeProtocol,
					"peer opened locally initiated stream %d",
					frame.StreamID,
				)
			}
			if limit, ok := c.effectiveInboundGoAwayLimit(); ok && frame.StreamID > limit {
				return c.connectionError(
					ErrCodeProtocol,
					"peer opened stream %d above GOAWAY last stream %d",
					frame.StreamID, limit,
				)
			}
			if frame.StreamID <= c.lastPeerStreamID {
				return c.connectionError(
					ErrCodeProtocol,
					"peer reused or skipped backwards to stream %d",
					frame.StreamID,
				)
			}
			c.lastPeerStreamID = frame.StreamID
			stream = c.newStream(frame.StreamID, StateOpen)
		default:
			return c.connectionError(
				ErrCodeProtocol,
				"HEADERS on untracked stream %d in state %s",
				frame.StreamID, state,
			)
		}
	} else {
		switch stream.state {
		case StateOpen:
			// Allowed.
		case StateHalfClosedLocal:
			// The peer may still send HEADERS until it ends its side.
		case StateReservedRemote:
			stream.setState(StateHalfClosedLocal)
		case StateClosed:
			if stream.tolerateInFlight() {
				if !frame.Flags.Has(FlagEndHeaders) {
					c.headerBlock = &pendingHeaderBlock{
						block:   HeaderBlock{StreamID: frame.StreamID},
						discard: true,
					}
				}
				return nil
			}
			return NewStreamError(
				frame.StreamID, ErrCodeStreamClosed,
				"HEADERS on closed stream",
			)
		case StateHalfClosedRemote:
			return NewStreamError(
				frame.StreamID, ErrCodeStreamClosed,
				"HEADERS after peer END_STREAM",
			)
		case StateReservedLocal:
			return c.connectionError(
				ErrCodeProtocol,
				"peer sent HEADERS on locally reserved stream %d",
				frame.StreamID,
			)
		case StateIdle:
			return c.connectionError(
				ErrCodeProtocol,
				"HEADERS on idle stream %d",
				frame.StreamID,
			)
		}
	}

	endStream := frame.Flags.Has(FlagEndStream)
	if endStream {
		stream.endStreamReceived = true
		stream.closeRemote()
	}

	block := HeaderBlock{
		StreamID:  frame.StreamID,
		EndStream: endStream,
		Fragments: append([]byte(nil), frame.headerBlockFragment()...),
	}
	if !frame.Flags.Has(FlagEndHeaders) {
		c.headerBlock = &pendingHeaderBlock{block: block}
		return nil
	}
	c.completeHeaderBlock(block)
	return nil
}

func (c *Conn) processPushPromise(frame Frame) error {
	if frame.StreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "PUSH_PROMISE frame with stream ID 0")
	}
	if c.role != RoleClient {
		return c.connectionError(ErrCodeProtocol, "client-to-server PUSH_PROMISE")
	}
	if frame.PromisedStreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "PUSH_PROMISE with promised stream ID 0")
	}
	if !c.isPeerStreamID(frame.PromisedStreamID) {
		return c.connectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE used stream ID %d with wrong parity",
			frame.PromisedStreamID,
		)
	}

	associated := c.streams[frame.StreamID]
	if associated == nil {
		return c.connectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE on untracked stream %d",
			frame.StreamID,
		)
	}
	if associated.state != StateOpen && associated.state != StateHalfClosedLocal {
		return c.connectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE on stream %d in state %s",
			frame.StreamID, associated.state,
		)
	}

	if frame.PromisedStreamID <= c.lastPeerStreamID || c.streams[frame.PromisedStreamID] != nil {
		return c.connectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE reserved non-increasing stream ID %d",
			frame.PromisedStreamID,
		)
	}
	if limit, ok := c.effectiveInboundGoAwayLimit(); ok && frame.PromisedStreamID > limit {
		return c.connectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE reserved stream %d above GOAWAY last stream %d",
			frame.PromisedStreamID, limit,
		)
	}

	c.lastPeerStreamID = frame.PromisedStreamID
	c.newStream(frame.PromisedStreamID, StateReservedRemote)

	block := HeaderBlock{
		StreamID:         frame.StreamID,
		PromisedStreamID: frame.PromisedStreamID,
		IsPush:           true,
		Fragments:        append([]byte(nil), frame.headerBlockFragment()...),
	}
	if !frame.Flags.Has(FlagEndHeaders) {
		c.headerBlock = &pendingHeaderBlock{block: block}
		return nil
	}
	c.completeHeaderBlock(block)
	return nil
}

func (c *Conn) processData(frame Frame) error {
	if frame.StreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "DATA frame with stream ID 0")
	}

	data := frame.dataPayload()
	length := int64(len(data))
	stream := c.streams[frame.StreamID]
	if stream == nil {
		if c.StreamState(frame.StreamID) == StateClosed {
			if err := c.accountDiscardedData(length); err != nil {
				return err
			}
			return NewStreamError(
				frame.StreamID, ErrCodeStreamClosed,
				"DATA on implicitly closed stream",
			)
		}
		return c.connectionError(
			ErrCodeProtocol,
			"DATA on idle stream %d",
			frame.StreamID,
		)
	}

	switch stream.state {
	case StateOpen, StateHalfClosedLocal:
		// Allowed.
	case StateClosed:
		if stream.tolerateInFlight() {
			if err := c.accountDiscardedData(length); err != nil {
				return err
			}
			return nil
		}
		if err := c.accountDiscardedData(length); err != nil {
			return err
		}
		return NewStreamError(
			frame.StreamID, ErrCodeStreamClosed,
			"DATA on closed stream",
		)
	case StateHalfClosedRemote:
		if err := c.accountDiscardedData(length); err != nil {
			return err
		}
		return NewStreamError(
			frame.StreamID, ErrCodeStreamClosed,
			"DATA after peer END_STREAM",
		)
	default:
		return c.connectionError(
			ErrCodeProtocol,
			"DATA on stream %d in state %s",
			frame.StreamID, stream.state,
		)
	}

	if length > 0 && length > c.connectionRecvWindow {
		return c.connectionError(
			ErrCodeFlowControl,
			"DATA length %d exceeds connection receive window %d",
			length, c.connectionRecvWindow,
		)
	}
	if length > 0 && length > stream.receiveWindow {
		return c.streamError(
			frame.StreamID, ErrCodeFlowControl,
			"DATA length %d exceeds stream receive window %d",
			length, stream.receiveWindow,
		)
	}

	c.connectionRecvWindow -= length
	stream.receiveWindow -= length

	endStream := frame.Flags.Has(FlagEndStream)
	if endStream {
		stream.endStreamReceived = true
		stream.closeRemote()
	}
	if c.cfg.OnData != nil {
		c.cfg.OnData(frame.StreamID, append([]byte(nil), data...), endStream)
	}
	return nil
}

func (c *Conn) accountDiscardedData(length int64) error {
	if length <= 0 {
		return nil
	}
	if length > c.connectionRecvWindow {
		return c.connectionError(
			ErrCodeFlowControl,
			"discarded DATA length %d exceeds connection receive window %d",
			length, c.connectionRecvWindow,
		)
	}
	c.connectionRecvWindow -= length
	return nil
}

func (c *Conn) processPriority(frame Frame) error {
	if frame.StreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "PRIORITY frame with stream ID 0")
	}
	if frame.StreamDependency == frame.StreamID {
		return NewStreamError(
			frame.StreamID, ErrCodeProtocol,
			"PRIORITY stream depends on itself",
		)
	}
	// PRIORITY is valid in every stream state and never opens a stream.
	return nil
}

func (c *Conn) processRSTStream(frame Frame) error {
	if frame.StreamID == 0 {
		return c.connectionError(ErrCodeProtocol, "RST_STREAM frame with stream ID 0")
	}

	stream := c.streams[frame.StreamID]
	if stream == nil {
		if c.StreamState(frame.StreamID) == StateClosed {
			return nil
		}
		return c.connectionError(
			ErrCodeProtocol,
			"RST_STREAM on idle stream %d",
			frame.StreamID,
		)
	}

	switch stream.state {
	case StateIdle:
		return c.connectionError(
			ErrCodeProtocol,
			"RST_STREAM on idle stream %d",
			frame.StreamID,
		)
	case StateClosed:
		// RST_STREAM can cross END_STREAM or RST_STREAM in flight.
		return nil
	default:
		stream.closeByRemoteReset()
		return nil
	}
}

func (c *Conn) processSettings(frame Frame) error {
	if frame.StreamID != 0 {
		return c.connectionError(
			ErrCodeProtocol,
			"SETTINGS frame with non-zero stream ID %d",
			frame.StreamID,
		)
	}
	if frame.Flags.Has(FlagAck) {
		if len(frame.Settings) != 0 || len(frame.Payload) != 0 {
			return c.connectionError(
				ErrCodeFrameSize,
				"SETTINGS ACK contains a payload",
			)
		}
		return nil
	}

	if err := c.applyPeerSettings(frame.Settings); err != nil {
		return err
	}
	if c.cfg.OnSettings != nil {
		c.cfg.OnSettings(frame.Settings)
	}
	return nil
}

func (c *Conn) applyPeerSettings(settings []Setting) error {
	for _, setting := range settings {
		if setting.ID != SettingInitialWindowSize {
			continue
		}
		nextInitial := int64(setting.Value)
		if nextInitial > MaxWindowSize {
			return c.connectionError(
				ErrCodeFlowControl,
				"SETTINGS_INITIAL_WINDOW_SIZE %d exceeds 2^31-1",
				setting.Value,
			)
		}

		delta := nextInitial - c.peerInitialWindow
		if delta == 0 {
			continue
		}

		// Validate all affected streams before mutating any of them.
		for _, stream := range c.streams {
			if stream.state != StateOpen && stream.state != StateHalfClosedRemote {
				continue
			}
			if stream.sendWindow+delta > MaxWindowSize {
				return c.connectionError(
					ErrCodeFlowControl,
					"stream %d send window would exceed 2^31-1",
					stream.id,
				)
			}
		}
		for _, stream := range c.streams {
			if stream.state != StateOpen && stream.state != StateHalfClosedRemote {
				continue
			}
			stream.sendWindow += delta
		}
		c.peerInitialWindow = nextInitial
	}
	return nil
}

func (c *Conn) processPing(frame Frame) error {
	if frame.StreamID != 0 {
		return c.connectionError(
			ErrCodeProtocol,
			"PING frame with non-zero stream ID %d",
			frame.StreamID,
		)
	}
	if len(frame.PingData) != 0 && len(frame.PingData) != 8 {
		return c.connectionError(
			ErrCodeFrameSize,
			"PING payload length %d is not 8",
			len(frame.PingData),
		)
	}
	return nil
}

func (c *Conn) processGoAway(frame Frame) error {
	if frame.StreamID != 0 {
		return c.connectionError(
			ErrCodeProtocol,
			"GOAWAY frame with non-zero stream ID %d",
			frame.StreamID,
		)
	}
	if int64(frame.LastStreamID) > MaxWindowSize {
		return c.connectionError(
			ErrCodeProtocol,
			"GOAWAY last stream ID has bit 31 set",
		)
	}
	if c.goAwayReceived && frame.LastStreamID > c.peerGoAwayLastID {
		return c.connectionError(
			ErrCodeProtocol,
			"GOAWAY last stream ID increased from %d to %d",
			c.peerGoAwayLastID, frame.LastStreamID,
		)
	}
	c.goAwayReceived = true
	c.peerGoAwayLastID = frame.LastStreamID
	return nil
}

func (c *Conn) processWindowUpdate(frame Frame) error {
	increment := frame.windowIncrement()
	if frame.StreamID == 0 {
		if increment == 0 {
			return c.connectionError(
				ErrCodeProtocol,
				"WINDOW_UPDATE with zero increment on connection",
			)
		}
		if c.connectionSendWindow+int64(increment) > MaxWindowSize {
			return c.connectionError(
				ErrCodeFlowControl,
				"connection send window would exceed 2^31-1",
			)
		}
		c.connectionSendWindow += int64(increment)
		return nil
	}

	stream := c.streams[frame.StreamID]
	if stream == nil {
		if c.StreamState(frame.StreamID) == StateClosed {
			// WINDOW_UPDATE can cross END_STREAM or RST_STREAM in flight.
			return nil
		}
		return c.connectionError(
			ErrCodeProtocol,
			"WINDOW_UPDATE on idle stream %d",
			frame.StreamID,
		)
	}

	if stream.state == StateClosed {
		return nil
	}
	if stream.state == StateIdle {
		return c.connectionError(
			ErrCodeProtocol,
			"WINDOW_UPDATE on idle stream %d",
			frame.StreamID,
		)
	}
	if increment == 0 {
		return c.streamError(
			frame.StreamID, ErrCodeProtocol,
			"WINDOW_UPDATE with zero increment on stream",
		)
	}
	if stream.sendWindow+int64(increment) > MaxWindowSize {
		return c.streamError(
			frame.StreamID, ErrCodeFlowControl,
			"stream send window would exceed 2^31-1",
		)
	}
	stream.sendWindow += int64(increment)
	return nil
}

// OpenStream opens a locally initiated stream. endStream sets the local side
// to half-closed immediately. The stream ID must have the correct parity and
// be strictly greater than every previously opened or reserved local stream.
func (c *Conn) OpenStream(streamID uint32, endStream bool) (*Stream, error) {
	if err := c.checkNoPendingSendHeaderBlock(); err != nil {
		return nil, err
	}
	if streamID == 0 {
		return nil, NewConnectionError(ErrCodeProtocol, "stream ID 0 cannot be opened")
	}
	if !c.isLocalStreamID(streamID) {
		return nil, NewConnectionError(
			ErrCodeProtocol,
			"stream ID %d has peer parity",
			streamID,
		)
	}
	if streamID <= c.lastLocalStreamID {
		return nil, NewConnectionError(
			ErrCodeProtocol,
			"stream ID %d is not greater than last local stream ID %d",
			streamID, c.lastLocalStreamID,
		)
	}
	if limit, ok := c.effectiveOutboundGoAwayLimit(); ok && streamID > limit {
		return nil, NewStreamError(
			streamID, ErrCodeRefusedStream,
			"stream ID %d exceeds GOAWAY last stream ID %d",
			streamID, limit,
		)
	}
	if _, exists := c.streams[streamID]; exists {
		return nil, NewConnectionError(
			ErrCodeProtocol,
			"stream ID %d already exists",
			streamID,
		)
	}

	state := StateOpen
	if endStream {
		state = StateHalfClosedLocal
	}
	stream := c.newStream(streamID, state)
	stream.endStreamSent = endStream
	c.lastLocalStreamID = streamID
	return stream, nil
}

// NewStream is an alias for OpenStream.
func (c *Conn) NewStream(streamID uint32, endStream bool) (*Stream, error) {
	return c.OpenStream(streamID, endStream)
}

// SendHeaders validates the local stream state and begins or completes a
// HEADERS header block. If END_HEADERS is not set, SendContinuation must be
// called before any other outbound operation.
func (c *Conn) SendHeaders(streamID uint32, flags Flags, fragment []byte) error {
	if c.sendHeaderBlock != nil {
		return NewConnectionError(
			ErrCodeProtocol,
			"outbound HEADERS for stream %d awaits CONTINUATION",
			c.sendHeaderBlock.streamID,
		)
	}
	if streamID == 0 {
		return NewConnectionError(ErrCodeProtocol, "HEADERS frame with stream ID 0")
	}

	stream := c.streams[streamID]
	if stream == nil {
		if !c.isLocalStreamID(streamID) {
			return NewConnectionError(
				ErrCodeProtocol,
				"locally opened stream %d has peer parity",
				streamID,
			)
		}
		if streamID <= c.lastLocalStreamID {
			return NewConnectionError(
				ErrCodeProtocol,
				"stream ID %d is not greater than last local stream ID %d",
				streamID, c.lastLocalStreamID,
			)
		}
		if limit, ok := c.effectiveOutboundGoAwayLimit(); ok && streamID > limit {
			return NewStreamError(
				streamID, ErrCodeRefusedStream,
				"stream ID %d exceeds GOAWAY last stream ID %d",
				streamID, limit,
			)
		}
		stream = c.newStream(streamID, StateOpen)
		c.lastLocalStreamID = streamID
	} else {
		switch stream.state {
		case StateOpen:
			// Allowed.
		case StateHalfClosedRemote:
			// The local side may still send until it ends.
		case StateReservedLocal:
			stream.setState(StateHalfClosedRemote)
		case StateHalfClosedLocal, StateClosed:
			return NewStreamError(
				streamID, ErrCodeStreamClosed,
				"cannot send HEADERS in state %s",
				stream.state,
			)
		case StateReservedRemote:
			return NewStreamError(
				streamID, ErrCodeProtocol,
				"cannot send HEADERS on remotely reserved stream",
			)
		case StateIdle:
			return NewConnectionError(ErrCodeProtocol, "HEADERS on idle stream")
		}
	}

	if flags.Has(FlagEndStream) {
		stream.endStreamSent = true
		stream.closeLocal()
	}
	if !flags.Has(FlagEndHeaders) {
		c.sendHeaderBlock = &pendingSendHeaderBlock{streamID: streamID}
	}
	return nil
}

// SendContinuation continues the outbound header block started by
// SendHeaders or SendPushPromise.
func (c *Conn) SendContinuation(streamID uint32, endHeaders bool, fragment []byte) error {
	if c.sendHeaderBlock == nil {
		return NewConnectionError(ErrCodeProtocol, "CONTINUATION without an outbound header block")
	}
	if streamID != c.sendHeaderBlock.streamID {
		return NewConnectionError(
			ErrCodeProtocol,
			"CONTINUATION for stream %d while stream %d is pending",
			streamID, c.sendHeaderBlock.streamID,
		)
	}
	if endHeaders {
		c.sendHeaderBlock = nil
	}
	return nil
}

// SendPushPromise reserves a locally initiated stream. Only a server may send
// PUSH_PROMISE. The associated stream must be open or half-closed (remote).
func (c *Conn) SendPushPromise(streamID, promisedStreamID uint32, endHeaders bool, fragment []byte) error {
	if c.sendHeaderBlock != nil {
		return NewConnectionError(
			ErrCodeProtocol,
			"outbound HEADERS for stream %d awaits CONTINUATION",
			c.sendHeaderBlock.streamID,
		)
	}
	if c.role != RoleServer {
		return NewConnectionError(ErrCodeProtocol, "client cannot send PUSH_PROMISE")
	}
	if streamID == 0 {
		return NewConnectionError(ErrCodeProtocol, "PUSH_PROMISE frame with stream ID 0")
	}
	if promisedStreamID == 0 {
		return NewConnectionError(ErrCodeProtocol, "PUSH_PROMISE promised stream ID 0")
	}
	associated := c.streams[streamID]
	if associated == nil ||
		(associated.state != StateOpen && associated.state != StateHalfClosedRemote) {
		return NewConnectionError(
			ErrCodeProtocol,
			"PUSH_PROMISE on invalid associated stream %d",
			streamID,
		)
	}
	if !c.isLocalStreamID(promisedStreamID) {
		return NewConnectionError(
			ErrCodeProtocol,
			"promised stream ID %d has peer parity",
			promisedStreamID,
		)
	}
	if promisedStreamID <= c.lastLocalStreamID {
		return NewConnectionError(
			ErrCodeProtocol,
			"promised stream ID %d is not increasing",
			promisedStreamID,
		)
	}
	if limit, ok := c.effectiveOutboundGoAwayLimit(); ok && promisedStreamID > limit {
		return NewStreamError(
			promisedStreamID, ErrCodeRefusedStream,
			"promised stream ID %d exceeds GOAWAY last stream ID %d",
			promisedStreamID, limit,
		)
	}

	c.newStream(promisedStreamID, StateReservedLocal)
	c.lastLocalStreamID = promisedStreamID
	if !endHeaders {
		c.sendHeaderBlock = &pendingSendHeaderBlock{
			streamID:         streamID,
			promisedStreamID: promisedStreamID,
			isPush:           true,
		}
	}
	return nil
}

// SendData consumes stream and connection send windows and optionally ends the
// local side. It returns a flow-control *Error without changing stream state
// when insufficient credit is available, so the call can be retried after
// WINDOW_UPDATE.
func (c *Conn) SendData(streamID uint32, data []byte, endStream bool) error {
	if c.sendHeaderBlock != nil {
		return NewConnectionError(
			ErrCodeProtocol,
			"outbound HEADERS for stream %d awaits CONTINUATION",
			c.sendHeaderBlock.streamID,
		)
	}
	if streamID == 0 {
		return NewConnectionError(ErrCodeProtocol, "DATA frame with stream ID 0")
	}
	stream := c.streams[streamID]
	if stream == nil {
		return NewStreamError(streamID, ErrCodeStreamClosed, "DATA on untracked stream")
	}
	if stream.state != StateOpen && stream.state != StateHalfClosedRemote {
		return NewStreamError(
			streamID, ErrCodeStreamClosed,
			"cannot send DATA in state %s",
			stream.state,
		)
	}

	length := int64(len(data))
	if length > 0 && length > c.connectionSendWindow {
		return NewConnectionError(
			ErrCodeFlowControl,
			"DATA length %d exceeds connection send window %d",
			length, c.connectionSendWindow,
		)
	}
	if length > 0 && length > stream.sendWindow {
		return NewStreamError(
			streamID, ErrCodeFlowControl,
			"DATA length %d exceeds stream send window %d",
			length, stream.sendWindow,
		)
	}

	c.connectionSendWindow -= length
	stream.sendWindow -= length
	if endStream {
		stream.endStreamSent = true
		stream.closeLocal()
	}
	return nil
}

// CanSendData reports whether n bytes can currently be sent on the stream.
func (c *Conn) CanSendData(streamID uint32, n int64) bool {
	stream := c.streams[streamID]
	if stream == nil || (stream.state != StateOpen && stream.state != StateHalfClosedRemote) {
		return false
	}
	return n >= 0 && (n == 0 || (n <= stream.sendWindow && n <= c.connectionSendWindow))
}

// SendRSTStream closes a local stream and records that RST_STREAM was sent.
// Inbound frames that were already in flight can subsequently be discarded.
func (c *Conn) SendRSTStream(streamID uint32, code ErrorCode) error {
	if err := c.checkNoPendingSendHeaderBlock(); err != nil {
		return err
	}
	if streamID == 0 {
		return NewConnectionError(ErrCodeProtocol, "RST_STREAM frame with stream ID 0")
	}
	stream := c.streams[streamID]
	if stream == nil {
		if c.StreamState(streamID) == StateIdle {
			return NewConnectionError(
				ErrCodeProtocol,
				"RST_STREAM on idle stream %d",
				streamID,
			)
		}
		return nil
	}
	if stream.state == StateIdle {
		return NewConnectionError(
			ErrCodeProtocol,
			"RST_STREAM on idle stream %d",
			streamID,
		)
	}
	stream.closeByLocalReset()
	return nil
}

// SendWindowUpdate grants additional receive credit to the peer. This updates
// this endpoint's local receive accounting; it does not change send windows.
func (c *Conn) SendWindowUpdate(streamID, increment uint32) error {
	if err := c.checkNoPendingSendHeaderBlock(); err != nil {
		return err
	}
	if increment == 0 {
		if streamID == 0 {
			return NewConnectionError(
				ErrCodeProtocol,
				"WINDOW_UPDATE with zero increment on connection",
			)
		}
		return NewStreamError(
			streamID, ErrCodeProtocol,
			"WINDOW_UPDATE with zero increment on stream",
		)
	}
	if streamID == 0 {
		if c.connectionRecvWindow+int64(increment) > MaxWindowSize {
			return NewConnectionError(
				ErrCodeFlowControl,
				"connection receive window would exceed 2^31-1",
			)
		}
		c.connectionRecvWindow += int64(increment)
		return nil
	}
	stream := c.streams[streamID]
	if stream == nil {
		return NewStreamError(
			streamID, ErrCodeStreamClosed,
			"WINDOW_UPDATE on untracked stream",
		)
	}
	if stream.state == StateClosed || stream.state == StateIdle {
		return nil
	}
	if stream.receiveWindow+int64(increment) > MaxWindowSize {
		return NewStreamError(
			streamID, ErrCodeFlowControl,
			"stream receive window would exceed 2^31-1",
		)
	}
	stream.receiveWindow += int64(increment)
	return nil
}

// SendSettings applies locally advertised SETTINGS values to receive-window
// accounting. Incoming peer SETTINGS must be passed to ProcessFrame instead.
func (c *Conn) SendSettings(settings ...Setting) error {
	if err := c.checkNoPendingSendHeaderBlock(); err != nil {
		return err
	}
	for _, setting := range settings {
		if setting.ID != SettingInitialWindowSize {
			continue
		}
		nextInitial := int64(setting.Value)
		if nextInitial > MaxWindowSize {
			return NewConnectionError(
				ErrCodeFlowControl,
				"SETTINGS_INITIAL_WINDOW_SIZE %d exceeds 2^31-1",
				setting.Value,
			)
		}
		delta := nextInitial - c.localInitialWindow
		if delta == 0 {
			continue
		}
		for _, stream := range c.streams {
			if stream.state == StateOpen || stream.state == StateHalfClosedLocal {
				stream.receiveWindow += delta
			}
		}
		c.localInitialWindow = nextInitial
	}
	return nil
}

// SendGoAway records a sent GOAWAY. Subsequent sent GOAWAY values must not
// increase, and new streams above lastStreamID are refused.
func (c *Conn) SendGoAway(lastStreamID uint32, code ErrorCode, debug []byte) error {
	if err := c.checkNoPendingSendHeaderBlock(); err != nil {
		return err
	}
	if int64(lastStreamID) > MaxWindowSize {
		return NewConnectionError(ErrCodeProtocol, "GOAWAY last stream ID has bit 31 set")
	}
	if c.goAwaySent && lastStreamID > c.localGoAwayLastID {
		return NewConnectionError(
			ErrCodeProtocol,
			"GOAWAY last stream ID increased from %d to %d",
			c.localGoAwayLastID, lastStreamID,
		)
	}
	c.goAwaySent = true
	c.localGoAwayLastID = lastStreamID
	return nil
}

// HeaderBlockFragments joins fragments for callers that assemble blocks
// outside this package.
func HeaderBlockFragments(fragments ...[]byte) []byte {
	var buf bytes.Buffer
	for _, fragment := range fragments {
		buf.Write(fragment)
	}
	return buf.Bytes()
}

func (c *Conn) String() string {
	return fmt.Sprintf(
		"http2.Conn{role:%d, streams:%d, send:%d, recv:%d, goaway:%t/%t}",
		c.role, len(c.streams), c.connectionSendWindow, c.connectionRecvWindow,
		c.goAwayReceived, c.goAwaySent,
	)
}
