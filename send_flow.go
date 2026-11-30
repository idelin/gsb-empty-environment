package h2flow

import (
	"fmt"
	"sort"
	"sync"
)

const (
	// DefaultInitialWindowSize is the HTTP/2 initial stream window (RFC 9113).
	DefaultInitialWindowSize uint32 = 65535
	// DefaultConnectionWindowSize is the HTTP/2 initial connection window.
	DefaultConnectionWindowSize uint32 = 65535
	// DefaultMaxFrameSize is the default SETTINGS_MAX_FRAME_SIZE.
	DefaultMaxFrameSize uint32 = 16384
	// MaxWindowSize is the largest legal HTTP/2 flow-control window.
	MaxWindowSize = 1<<31 - 1
)

// StreamState is the portion of the HTTP/2 stream lifecycle that affects
// sending DATA.
type StreamState uint8

const (
	StreamOpen StreamState = iota
	StreamHalfClosedLocal
	StreamHalfClosedRemote
	StreamClosed
)

func (s StreamState) String() string {
	switch s {
	case StreamOpen:
		return "open"
	case StreamHalfClosedLocal:
		return "half-closed-local"
	case StreamHalfClosedRemote:
		return "half-closed-remote"
	default:
		return "closed"
	}
}

// SendStreamInfo is an immutable snapshot of a sending stream.
type SendStreamInfo struct {
	ID         uint32
	SendWindow int64
	State      StreamState
}

// SendConfig configures a SendFlowController. ConnectionWindow and
// MaxFrameSize use HTTP/2 defaults when zero. InitialWindowSize is used as
// provided, including zero.
type SendConfig struct {
	InitialWindowSize uint32
	ConnectionWindow  uint32
	MaxFrameSize      uint32
}

// DefaultSendConfig returns the standard HTTP/2 sender configuration.
func DefaultSendConfig() SendConfig {
	return SendConfig{
		InitialWindowSize: DefaultInitialWindowSize,
		ConnectionWindow:  DefaultConnectionWindowSize,
		MaxFrameSize:      DefaultMaxFrameSize,
	}
}

// SendFlowController implements the sender half of HTTP/2 connection- and
// stream-level flow control. It is safe for concurrent use.
type SendFlowController struct {
	mu sync.Mutex

	connectionWindow int64
	initialWindow    int64
	maxFrameSize     uint32

	streams map[uint32]*sendStream
}

type sendStream struct {
	id     uint32
	window int64
	state  StreamState
}

// NewSendFlowController creates a sender-side controller. The initial stream
// window and optional maximum frame size default to 65535 and 16384
// respectively. The connection window starts at 65535 as required by HTTP/2.
func NewSendFlowController(initialWindow uint32, maxFrameSize ...uint32) *SendFlowController {
	cfg := DefaultSendConfig()
	if int64(initialWindow) > MaxWindowSize {
		initialWindow = uint32(MaxWindowSize)
	}
	cfg.InitialWindowSize = initialWindow
	if len(maxFrameSize) > 0 && maxFrameSize[0] != 0 {
		cfg.MaxFrameSize = maxFrameSize[0]
	}
	controller, err := NewSendFlowControllerWithConfig(cfg)
	if err != nil {
		panic(err) // The arguments are normalized to a valid configuration.
	}
	return controller
}

// NewSendFlowControllerWithConfig creates a sender-side controller from cfg.
func NewSendFlowControllerWithConfig(cfg SendConfig) (*SendFlowController, error) {
	if cfg.ConnectionWindow == 0 {
		cfg.ConnectionWindow = DefaultConnectionWindowSize
	}
	if cfg.MaxFrameSize == 0 {
		cfg.MaxFrameSize = DefaultMaxFrameSize
	}
	if int64(cfg.InitialWindowSize) > MaxWindowSize {
		return nil, fmt.Errorf("%w: initial stream window must not exceed 2^31-1", ErrInvalidArgument)
	}
	if int64(cfg.ConnectionWindow) > MaxWindowSize {
		return nil, fmt.Errorf("%w: connection window must not exceed 2^31-1", ErrInvalidArgument)
	}
	return &SendFlowController{
		connectionWindow: int64(cfg.ConnectionWindow),
		initialWindow:    int64(cfg.InitialWindowSize),
		maxFrameSize:     cfg.MaxFrameSize,
		streams:          make(map[uint32]*sendStream),
	}, nil
}

// OpenStream registers a stream whose send window starts at the current
// SETTINGS_INITIAL_WINDOW_SIZE.
func (c *SendFlowController) OpenStream(streamID uint32) error {
	if streamID == 0 {
		return fmt.Errorf("%w: stream id 0 is reserved for the connection", ErrInvalidArgument)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if _, exists := c.streams[streamID]; exists {
		return fmt.Errorf("%w: %d", ErrStreamExists, streamID)
	}
	c.streams[streamID] = &sendStream{
		id:     streamID,
		window: c.initialWindow,
		state:  StreamOpen,
	}
	return nil
}

// CloseStream removes a stream from flow-control accounting. Sending on it
// afterwards fails with ErrUnknownStream.
func (c *SendFlowController) CloseStream(streamID uint32) {
	c.mu.Lock()
	delete(c.streams, streamID)
	c.mu.Unlock()
}

// HalfCloseLocal records that this endpoint has stopped sending on a stream.
func (c *SendFlowController) HalfCloseLocal(streamID uint32) error {
	return c.transition(streamID, true)
}

// HalfCloseRemote records that the peer has stopped sending on a stream. The
// local endpoint may continue sending until HalfCloseLocal is called.
func (c *SendFlowController) HalfCloseRemote(streamID uint32) error {
	return c.transition(streamID, false)
}

func (c *SendFlowController) transition(streamID uint32, local bool) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	st, ok := c.streams[streamID]
	if !ok {
		return fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	if st.state == StreamClosed {
		return fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
	}
	if local {
		if st.state == StreamHalfClosedRemote {
			st.state = StreamClosed
		} else {
			st.state = StreamHalfClosedLocal
		}
	} else {
		if st.state == StreamHalfClosedLocal {
			st.state = StreamClosed
		} else {
			st.state = StreamHalfClosedRemote
		}
	}
	return nil
}

// ConnectionWindow returns the current connection-level send window.
func (c *SendFlowController) ConnectionWindow() int64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.connectionWindow
}

// StreamWindow returns a stream's current send window and whether the stream
// is registered. The window is allowed to be negative after a reduction of
// SETTINGS_INITIAL_WINDOW_SIZE.
func (c *SendFlowController) StreamWindow(streamID uint32) (int64, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	st, ok := c.streams[streamID]
	if !ok {
		return 0, false
	}
	return st.window, true
}

// StreamInfo returns a stream snapshot.
func (c *SendFlowController) StreamInfo(streamID uint32) (SendStreamInfo, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	st, ok := c.streams[streamID]
	if !ok {
		return SendStreamInfo{}, false
	}
	return SendStreamInfo{ID: st.id, SendWindow: st.window, State: st.state}, true
}

// Streams returns all sending streams sorted by stream ID.
func (c *SendFlowController) Streams() []SendStreamInfo {
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]SendStreamInfo, 0, len(c.streams))
	for _, st := range c.streams {
		out = append(out, SendStreamInfo{ID: st.id, SendWindow: st.window, State: st.state})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// InitialWindowSize returns the current SETTINGS_INITIAL_WINDOW_SIZE used for
// newly opened streams.
func (c *SendFlowController) InitialWindowSize() uint32 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return uint32(c.initialWindow)
}

// MaxFrameSize returns the peer's maximum DATA frame size.
func (c *SendFlowController) MaxFrameSize() uint32 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.maxFrameSize
}

// SetMaxFrameSize applies a received SETTINGS_MAX_FRAME_SIZE value.
func (c *SendFlowController) SetMaxFrameSize(size uint32) error {
	if size == 0 {
		return fmt.Errorf("%w: max frame size must be positive", ErrInvalidArgument)
	}
	c.mu.Lock()
	c.maxFrameSize = size
	c.mu.Unlock()
	return nil
}

// Available returns how many bytes a DATA frame may carry right now:
// min(connection window, stream window, SETTINGS_MAX_FRAME_SIZE), clamped at
// zero. It returns zero for unknown or non-sendable streams.
func (c *SendFlowController) Available(streamID uint32) int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.availableLocked(streamID)
}

func (c *SendFlowController) availableLocked(streamID uint32) int {
	st, ok := c.streams[streamID]
	if !ok || st.state == StreamHalfClosedLocal || st.state == StreamClosed {
		return 0
	}
	limit := st.window
	if c.connectionWindow < limit {
		limit = c.connectionWindow
	}
	if int64(c.maxFrameSize) < limit {
		limit = int64(c.maxFrameSize)
	}
	if limit <= 0 {
		return 0
	}
	return int(limit)
}

// Grant reserves up to limit bytes for a DATA frame and atomically debits the
// connection and stream windows. It always applies the
// min(connection, stream, max frame) rule. A zero grant with a BlockedError
// means the caller should wait for more quota.
func (c *SendFlowController) Grant(streamID uint32, limit int) (int, error) {
	if limit <= 0 {
		return 0, fmt.Errorf("%w: grant limit must be positive", ErrInvalidArgument)
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.streams[streamID]
	if !ok {
		return 0, fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	if st.state == StreamHalfClosedLocal || st.state == StreamClosed {
		return 0, fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
	}
	available := int64(limit)
	if int64(c.maxFrameSize) < available {
		available = int64(c.maxFrameSize)
	}
	if c.connectionWindow < available {
		available = c.connectionWindow
	}
	if st.window < available {
		available = st.window
	}
	if available <= 0 {
		return 0, &BlockedError{
			StreamID:         streamID,
			ConnectionWindow: c.connectionWindow,
			StreamWindow:     st.window,
			MaxFrameSize:     c.maxFrameSize,
			Requested:        limit,
		}
	}
	c.connectionWindow -= available
	st.window -= available
	return int(available), nil
}

// SendData atomically debits exactly size bytes. It is stricter than Grant: it
// fails if size exceeds the current connection window, stream window, or
// maximum frame size.
func (c *SendFlowController) SendData(streamID uint32, size int) error {
	if size <= 0 {
		return fmt.Errorf("%w: DATA size must be positive", ErrInvalidArgument)
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.streams[streamID]
	if !ok {
		return fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	if st.state == StreamHalfClosedLocal || st.state == StreamClosed {
		return fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
	}
	if size > int(c.maxFrameSize) {
		return fmt.Errorf("%w: %d > %d", ErrFrameTooLarge, size, c.maxFrameSize)
	}
	if int64(size) > c.connectionWindow || int64(size) > st.window {
		return &BlockedError{
			StreamID:         streamID,
			ConnectionWindow: c.connectionWindow,
			StreamWindow:     st.window,
			MaxFrameSize:     c.maxFrameSize,
			Requested:        size,
		}
	}
	c.connectionWindow -= int64(size)
	st.window -= int64(size)
	return nil
}

// UpdateWindow applies a WINDOW_UPDATE. streamID 0 updates the connection
// window; any other value updates that stream. Increments above 2^31-1 and
// any increment that would raise a window above 2^31-1 return a
// FlowControlError. A zero increment is a ProtocolError as required by
// RFC 9113 Section 6.9.
func (c *SendFlowController) UpdateWindow(streamID, increment uint32) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	level := LevelStream
	if streamID == 0 {
		level = LevelConnection
	}
	if increment == 0 {
		return &ProtocolError{
			Level:    level,
			StreamID: streamID,
			Code:     CodeProtocolError,
			Detail:   "WINDOW_UPDATE increment must be non-zero",
		}
	}
	if int64(increment) > MaxWindowSize {
		return &FlowControlError{
			Level:    level,
			StreamID: streamID,
			Code:     CodeFlowControlError,
			Limit:    MaxWindowSize,
			Detail:   "WINDOW_UPDATE increment exceeds 2^31-1",
		}
	}

	if streamID == 0 {
		next := c.connectionWindow + int64(increment)
		if next > MaxWindowSize {
			return &FlowControlError{
				Level:  LevelConnection,
				Code:   CodeFlowControlError,
				Window: c.connectionWindow,
				Limit:  MaxWindowSize,
				Detail: "connection send window would exceed 2^31-1",
			}
		}
		c.connectionWindow = next
		return nil
	}

	st, ok := c.streams[streamID]
	if !ok {
		return fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	next := st.window + int64(increment)
	if next > MaxWindowSize {
		return &FlowControlError{
			Level:    LevelStream,
			StreamID: streamID,
			Code:     CodeFlowControlError,
			Window:   st.window,
			Limit:    MaxWindowSize,
			Detail:   "stream send window would exceed 2^31-1",
		}
	}
	st.window = next
	return nil
}

// UpdateInitialWindowSize applies a peer SETTINGS_INITIAL_WINDOW_SIZE change.
// The delta is applied retroactively to every registered open or half-closed
// stream. Negative resulting windows are valid; DATA remains blocked until
// WINDOW_UPDATE restores a positive window. A SETTINGS value or resulting
// stream window above 2^31-1 is a connection-level FLOW_CONTROL_ERROR, as
// specified by RFC 9113 Section 6.9.2.
func (c *SendFlowController) UpdateInitialWindowSize(newInitial uint32) error {
	if int64(newInitial) > MaxWindowSize {
		return &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Limit:  MaxWindowSize,
			Detail: "SETTINGS_INITIAL_WINDOW_SIZE exceeds 2^31-1",
		}
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	delta := int64(newInitial) - c.initialWindow
	for _, st := range c.streams {
		if st.state == StreamClosed {
			continue
		}
		if st.window+delta > MaxWindowSize {
			return &FlowControlError{
				Level:    LevelConnection,
				StreamID: st.id,
				Code:     CodeFlowControlError,
				Window:   st.window,
				Limit:    MaxWindowSize,
				Detail:   "SETTINGS_INITIAL_WINDOW_SIZE would make a stream window exceed 2^31-1",
			}
		}
	}
	for _, st := range c.streams {
		if st.state == StreamClosed {
			continue
		}
		st.window += delta
	}
	c.initialWindow = int64(newInitial)
	return nil
}

// SetInitialWindowSize is an alias for UpdateInitialWindowSize.
func (c *SendFlowController) SetInitialWindowSize(newInitial uint32) error {
	return c.UpdateInitialWindowSize(newInitial)
}
