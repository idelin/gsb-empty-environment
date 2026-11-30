package h2flow

import (
	"fmt"
	"sort"
	"sync"
)

// ReceiveConfig configures a ReceiveFlowController. Zero values for
// ConnectionWindow and the Max* fields use HTTP/2-safe defaults. An explicit
// InitialWindowSize of zero is valid.
type ReceiveConfig struct {
	InitialWindowSize      uint32
	ConnectionWindow       uint32
	MaxStreamWindow        uint32
	MaxConnectionWindow    uint32
	UpdateThresholdDivisor uint32
}

// DefaultReceiveConfig returns a configuration with HTTP/2 default windows
// and the RFC 9113 maximum expansion limit.
func DefaultReceiveConfig() ReceiveConfig {
	return ReceiveConfig{
		InitialWindowSize:      DefaultInitialWindowSize,
		ConnectionWindow:       DefaultConnectionWindowSize,
		MaxStreamWindow:        uint32(MaxWindowSize),
		MaxConnectionWindow:    uint32(MaxWindowSize),
		UpdateThresholdDivisor: 4,
	}
}

// ReceiveStreamInfo is an immutable snapshot of a receiving stream.
type ReceiveStreamInfo struct {
	ID            uint32
	TargetWindow  int64
	Window        int64
	Unconsumed    int64
	PendingUpdate int64
}

// ReceiveConnectionInfo is an immutable snapshot of connection-level receive
// accounting.
type ReceiveConnectionInfo struct {
	TargetWindow  int64
	Window        int64
	Unconsumed    int64
	PendingUpdate int64
}

// ReceiveFlowController implements the receiver half of HTTP/2 flow control.
// It keeps received-but-unconsumed bytes separate from consumed bytes whose
// quota has not yet been returned to the peer.
//
// A WINDOW_UPDATE is emitted only when pendingUpdate reaches one quarter (by
// default) of the current target window. This avoids a stream of tiny updates
// on every Consume call while still keeping the peer's window open.
type ReceiveFlowController struct {
	mu sync.Mutex

	initialWindow          int64
	connectionTarget       int64
	connectionWindow       int64
	connectionUnconsumed   int64
	connectionPending      int64
	maxStreamWindow        int64
	maxConnectionWindow    int64
	updateThresholdDivisor int64

	streams map[uint32]*recvStream
	closed  map[uint32]struct{}
}

type recvStream struct {
	id            uint32
	targetWindow  int64
	window        int64
	unconsumed    int64
	pendingUpdate int64
}

// NewReceiveFlowController creates a receiver using the HTTP/2 default
// connection window and the RFC maximum target. If initialWindow is omitted,
// 65535 is used.
func NewReceiveFlowController(initialWindow ...uint32) *ReceiveFlowController {
	cfg := DefaultReceiveConfig()
	if len(initialWindow) > 0 {
		cfg.InitialWindowSize = initialWindow[0]
	}
	r, err := NewReceiveFlowControllerWithConfig(cfg)
	if err != nil {
		panic(err) // The defaults and a uint32 initial window are valid.
	}
	return r
}

// NewReceiveFlowControllerWithConfig creates a receiver from cfg.
func NewReceiveFlowControllerWithConfig(cfg ReceiveConfig) (*ReceiveFlowController, error) {
	if cfg.ConnectionWindow == 0 {
		cfg.ConnectionWindow = DefaultConnectionWindowSize
	}
	if cfg.MaxStreamWindow == 0 {
		cfg.MaxStreamWindow = uint32(MaxWindowSize)
	}
	if cfg.MaxConnectionWindow == 0 {
		cfg.MaxConnectionWindow = uint32(MaxWindowSize)
	}
	if cfg.UpdateThresholdDivisor == 0 {
		cfg.UpdateThresholdDivisor = 4
	}
	if int64(cfg.InitialWindowSize) > MaxWindowSize ||
		int64(cfg.ConnectionWindow) > MaxWindowSize ||
		int64(cfg.MaxStreamWindow) > MaxWindowSize ||
		int64(cfg.MaxConnectionWindow) > MaxWindowSize {
		return nil, fmt.Errorf("%w: receive windows must not exceed 2^31-1", ErrInvalidArgument)
	}
	if int64(cfg.InitialWindowSize) > int64(cfg.MaxStreamWindow) {
		return nil, fmt.Errorf("%w: initial stream window exceeds max stream window", ErrInvalidArgument)
	}
	if int64(cfg.ConnectionWindow) > int64(cfg.MaxConnectionWindow) {
		return nil, fmt.Errorf("%w: connection window exceeds max connection window", ErrInvalidArgument)
	}
	return &ReceiveFlowController{
		initialWindow:          int64(cfg.InitialWindowSize),
		connectionTarget:       int64(cfg.ConnectionWindow),
		connectionWindow:       int64(cfg.ConnectionWindow),
		maxStreamWindow:        int64(cfg.MaxStreamWindow),
		maxConnectionWindow:    int64(cfg.MaxConnectionWindow),
		updateThresholdDivisor: int64(cfg.UpdateThresholdDivisor),
		streams:                make(map[uint32]*recvStream),
		closed:                 make(map[uint32]struct{}),
	}, nil
}

// OpenStream registers a stream using the current initial receive window.
func (r *ReceiveFlowController) OpenStream(streamID uint32) error {
	if streamID == 0 {
		return fmt.Errorf("%w: stream id 0 is reserved for the connection", ErrInvalidArgument)
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if _, closed := r.closed[streamID]; closed {
		return fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
	}
	if _, exists := r.streams[streamID]; exists {
		return fmt.Errorf("%w: %d", ErrStreamExists, streamID)
	}
	r.openStreamLocked(streamID)
	return nil
}

func (r *ReceiveFlowController) openStreamLocked(streamID uint32) *recvStream {
	st := &recvStream{
		id:           streamID,
		targetWindow: r.initialWindow,
		window:       r.initialWindow,
	}
	r.streams[streamID] = st
	return st
}

// CloseStream removes a stream and remembers that its ID is closed so a later
// DATA frame is not silently accepted. WINDOW_UPDATE quota that was already
// sent is not clawed back, matching HTTP/2's window semantics.
func (r *ReceiveFlowController) CloseStream(streamID uint32) {
	r.mu.Lock()
	defer r.mu.Unlock()
	st, ok := r.streams[streamID]
	if ok {
		r.connectionUnconsumed -= st.unconsumed
		r.connectionPending -= st.pendingUpdate
		delete(r.streams, streamID)
	}
	r.closed[streamID] = struct{}{}
}

// ReceiveData applies an incoming DATA frame of n bytes. It checks both
// windows before mutating any state. If the payload exceeds either the
// connection or stream window, it returns a FlowControlError immediately and
// no quota is consumed.
//
// The stream is registered automatically on its first DATA frame if it has
// not already been opened.
func (r *ReceiveFlowController) ReceiveData(streamID uint32, n int) error {
	if streamID == 0 {
		return fmt.Errorf("%w: DATA on stream 0", ErrInvalidArgument)
	}
	if n < 0 {
		return fmt.Errorf("%w: negative DATA length", ErrInvalidArgument)
	}
	r.mu.Lock()
	defer r.mu.Unlock()

	if _, closed := r.closed[streamID]; closed {
		return fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
	}
	if n == 0 {
		if _, ok := r.streams[streamID]; !ok {
			r.openStreamLocked(streamID)
		}
		return nil
	}

	if int64(n) > r.connectionWindow {
		return &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Window: r.connectionWindow,
			Limit:  r.connectionTarget,
			Detail: "incoming DATA exceeds the connection receive window",
		}
	}
	st, ok := r.streams[streamID]
	if !ok {
		st = r.openStreamLocked(streamID)
	}
	if int64(n) > st.window {
		return &FlowControlError{
			Level:    LevelStream,
			StreamID: streamID,
			Code:     CodeFlowControlError,
			Window:   st.window,
			Limit:    st.targetWindow,
			Detail:   "incoming DATA exceeds the stream receive window",
		}
	}

	r.connectionWindow -= int64(n)
	r.connectionUnconsumed += int64(n)
	st.window -= int64(n)
	st.unconsumed += int64(n)
	return nil
}

// OnData is an alias for ReceiveData.
func (r *ReceiveFlowController) OnData(streamID uint32, n int) error {
	return r.ReceiveData(streamID, n)
}

// Consume marks n received bytes as consumed by the application and returns
// any WINDOW_UPDATE frames that crossed the current threshold. The connection
// and stream layers are updated together because every DATA byte counts
// against both.
func (r *ReceiveFlowController) Consume(streamID uint32, n int) ([]Frame, error) {
	if n < 0 {
		return nil, fmt.Errorf("%w: negative consume length", ErrInvalidArgument)
	}
	r.mu.Lock()
	defer r.mu.Unlock()

	st, ok := r.streams[streamID]
	if !ok {
		if _, closed := r.closed[streamID]; closed {
			return nil, fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
		}
		return nil, fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	if int64(n) > st.unconsumed {
		return nil, fmt.Errorf("%w: stream %d has %d unconsumed bytes, consume %d",
			ErrConsumeExceedsData, streamID, st.unconsumed, n)
	}
	if n == 0 {
		return nil, nil
	}

	st.unconsumed -= int64(n)
	st.pendingUpdate += int64(n)
	r.connectionUnconsumed -= int64(n)
	r.connectionPending += int64(n)

	frames := make([]Frame, 0, 2)
	if st.pendingUpdate >= r.threshold(st.targetWindow) {
		increment := st.pendingUpdate
		st.pendingUpdate = 0
		st.window += increment
		frames = append(frames, WindowUpdateFrame(streamID, uint32(increment)))
	}
	if r.connectionPending >= r.threshold(r.connectionTarget) {
		increment := r.connectionPending
		r.connectionPending = 0
		r.connectionWindow += increment
		frames = append(frames, WindowUpdateFrame(0, uint32(increment)))
	}
	return frames, nil
}

func (r *ReceiveFlowController) threshold(target int64) int64 {
	divisor := r.updateThresholdDivisor
	if divisor < 1 {
		divisor = 4
	}
	t := target / divisor
	if t < 1 {
		t = 1
	}
	return t
}

// FlushStream returns the stream's entire pending quota update, if any.
func (r *ReceiveFlowController) FlushStream(streamID uint32) (Frame, bool, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	st, ok := r.streams[streamID]
	if !ok {
		if _, closed := r.closed[streamID]; closed {
			return Frame{}, false, fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
		}
		return Frame{}, false, fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	return r.flushStreamLocked(st)
}

func (r *ReceiveFlowController) flushStreamLocked(st *recvStream) (Frame, bool, error) {
	if st.pendingUpdate == 0 {
		return Frame{}, false, nil
	}
	increment := st.pendingUpdate
	st.pendingUpdate = 0
	st.window += increment
	return WindowUpdateFrame(st.id, uint32(increment)), true, nil
}

// FlushConnection returns the connection's entire pending quota update, if
// any.
func (r *ReceiveFlowController) FlushConnection() (Frame, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.connectionPending == 0 {
		return Frame{}, false
	}
	increment := r.connectionPending
	r.connectionPending = 0
	r.connectionWindow += increment
	return WindowUpdateFrame(0, uint32(increment)), true
}

// FlushAll returns every pending stream and connection update. Stream updates
// are sorted by stream ID and the connection update is last.
func (r *ReceiveFlowController) FlushAll() []Frame {
	r.mu.Lock()
	defer r.mu.Unlock()
	ids := make([]uint32, 0, len(r.streams))
	for id := range r.streams {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	frames := make([]Frame, 0, len(ids)+1)
	for _, id := range ids {
		if frame, ok, _ := r.flushStreamLocked(r.streams[id]); ok {
			frames = append(frames, frame)
		}
	}
	if frame, ok := r.flushConnectionLocked(); ok {
		frames = append(frames, frame)
	}
	return frames
}

func (r *ReceiveFlowController) flushConnectionLocked() (Frame, bool) {
	if r.connectionPending == 0 {
		return Frame{}, false
	}
	increment := r.connectionPending
	r.connectionPending = 0
	r.connectionWindow += increment
	return WindowUpdateFrame(0, uint32(increment)), true
}

// GrowStreamWindow raises a stream's advertised target receive window to
// target. It returns a WINDOW_UPDATE only when the target increases. Shrinking
// is deliberately unsupported because HTTP/2 cannot retract credit already
// advertised.
func (r *ReceiveFlowController) GrowStreamWindow(streamID uint32, target uint32) (Frame, bool, error) {
	if int64(target) > MaxWindowSize {
		return Frame{}, false, &FlowControlError{
			Level:    LevelStream,
			StreamID: streamID,
			Code:     CodeFlowControlError,
			Limit:    MaxWindowSize,
			Detail:   "receive window target exceeds 2^31-1",
		}
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	st, ok := r.streams[streamID]
	if !ok {
		if _, closed := r.closed[streamID]; closed {
			return Frame{}, false, fmt.Errorf("%w: %d", ErrStreamClosed, streamID)
		}
		return Frame{}, false, fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	if int64(target) > r.maxStreamWindow {
		return Frame{}, false, &FlowControlError{
			Level:    LevelStream,
			StreamID: streamID,
			Code:     CodeFlowControlError,
			Limit:    r.maxStreamWindow,
			Detail:   "receive window target exceeds configured maximum",
		}
	}
	if int64(target) <= st.targetWindow {
		return Frame{}, false, nil
	}
	increment := int64(target) - st.targetWindow
	st.targetWindow = int64(target)
	st.window += increment
	return WindowUpdateFrame(streamID, uint32(increment)), true, nil
}

// GrowConnectionWindow raises the connection target receive window. It returns
// a connection WINDOW_UPDATE only when target increases.
func (r *ReceiveFlowController) GrowConnectionWindow(target uint32) (Frame, bool, error) {
	if int64(target) > MaxWindowSize {
		return Frame{}, false, &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Limit:  MaxWindowSize,
			Detail: "receive window target exceeds 2^31-1",
		}
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if int64(target) > r.maxConnectionWindow {
		return Frame{}, false, &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Limit:  r.maxConnectionWindow,
			Detail: "receive window target exceeds configured maximum",
		}
	}
	if int64(target) <= r.connectionTarget {
		return Frame{}, false, nil
	}
	increment := int64(target) - r.connectionTarget
	r.connectionTarget = int64(target)
	r.connectionWindow += increment
	return WindowUpdateFrame(0, uint32(increment)), true, nil
}

// SetInitialWindowSize changes the window used for streams opened later. It
// does not retroactively alter existing streams; call GrowStreamWindow for
// those, which is exactly what an HTTP/2 SETTINGS change plus WINDOW_UPDATEs
// requires.
func (r *ReceiveFlowController) SetInitialWindowSize(window uint32) error {
	if int64(window) > MaxWindowSize {
		return &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Limit:  MaxWindowSize,
			Detail: "SETTINGS_INITIAL_WINDOW_SIZE exceeds 2^31-1",
		}
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if int64(window) > r.maxStreamWindow {
		return &FlowControlError{
			Level:  LevelConnection,
			Code:   CodeFlowControlError,
			Limit:  r.maxStreamWindow,
			Detail: "SETTINGS_INITIAL_WINDOW_SIZE exceeds configured maximum",
		}
	}
	r.initialWindow = int64(window)
	return nil
}

// InitialWindowSize returns the receive window assigned to new streams.
func (r *ReceiveFlowController) InitialWindowSize() uint32 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return uint32(r.initialWindow)
}

// MaxStreamWindow returns the configured maximum stream target.
func (r *ReceiveFlowController) MaxStreamWindow() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.maxStreamWindow
}

// MaxConnectionWindow returns the configured maximum connection target.
func (r *ReceiveFlowController) MaxConnectionWindow() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.maxConnectionWindow
}

// StreamWindow returns a stream's currently advertised receive window.
func (r *ReceiveFlowController) StreamWindow(streamID uint32) (int64, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	st, ok := r.streams[streamID]
	if !ok {
		return 0, false
	}
	return st.window, true
}

// ConnectionWindow returns the connection receive window.
func (r *ReceiveFlowController) ConnectionWindow() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.connectionWindow
}

// Unconsumed returns the received-but-not-consumed bytes for a stream.
func (r *ReceiveFlowController) Unconsumed(streamID uint32) int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	if st, ok := r.streams[streamID]; ok {
		return st.unconsumed
	}
	return 0
}

// PendingUpdate returns the consumed bytes whose quota has not yet been
// returned for a stream.
func (r *ReceiveFlowController) PendingUpdate(streamID uint32) int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	if st, ok := r.streams[streamID]; ok {
		return st.pendingUpdate
	}
	return 0
}

// ConnectionUnconsumed returns received-but-not-consumed bytes across all
// streams.
func (r *ReceiveFlowController) ConnectionUnconsumed() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.connectionUnconsumed
}

// ConnectionPendingUpdate returns consumed connection quota not yet returned.
func (r *ReceiveFlowController) ConnectionPendingUpdate() int64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.connectionPending
}

// StreamInfo returns a stream snapshot.
func (r *ReceiveFlowController) StreamInfo(streamID uint32) (ReceiveStreamInfo, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	st, ok := r.streams[streamID]
	if !ok {
		return ReceiveStreamInfo{}, false
	}
	return ReceiveStreamInfo{
		ID:            st.id,
		TargetWindow:  st.targetWindow,
		Window:        st.window,
		Unconsumed:    st.unconsumed,
		PendingUpdate: st.pendingUpdate,
	}, true
}

// ConnectionInfo returns a connection accounting snapshot.
func (r *ReceiveFlowController) ConnectionInfo() ReceiveConnectionInfo {
	r.mu.Lock()
	defer r.mu.Unlock()
	return ReceiveConnectionInfo{
		TargetWindow:  r.connectionTarget,
		Window:        r.connectionWindow,
		Unconsumed:    r.connectionUnconsumed,
		PendingUpdate: r.connectionPending,
	}
}

// Streams returns all receiving streams sorted by stream ID.
func (r *ReceiveFlowController) Streams() []ReceiveStreamInfo {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]ReceiveStreamInfo, 0, len(r.streams))
	for _, st := range r.streams {
		out = append(out, ReceiveStreamInfo{
			ID:            st.id,
			TargetWindow:  st.targetWindow,
			Window:        st.window,
			Unconsumed:    st.unconsumed,
			PendingUpdate: st.pendingUpdate,
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}
