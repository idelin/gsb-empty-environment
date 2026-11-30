package h2flow

import (
	"context"
	"errors"
	"fmt"
	"sync"
)

// Scheduler multiplexes control frames and DATA across admitted streams. It
// enforces MAX_CONCURRENT_STREAMS admission and uses smooth weighted round
// robin (WRR) for DATA. Streams with a non-positive send window are suspended
// and excluded from the WRR round until WINDOW_UPDATE or SETTINGS restores
// positive credit.
//
// Control frames always take priority over DATA, including when a DATA stream
// has queued bytes ready to send.
type Scheduler struct {
	mu sync.Mutex

	flow          *SendFlowController
	maxConcurrent uint32
	admitted      map[uint32]*scheduledStream
	order         []uint32
	control       []Frame
	wake          chan struct{}
	closed        bool
}

type scheduledStream struct {
	id        uint32
	weight    int64
	current   int64
	chunks    [][]byte
	suspended bool
}

// NewScheduler creates a scheduler with an optional send-flow controller. If
// flow is omitted, a default controller with a 65535 stream window and 16384
// maximum frame size is created. A maxConcurrentStreams value of zero means
// unlimited admission.
func NewScheduler(maxConcurrentStreams uint32, flow ...*SendFlowController) *Scheduler {
	f := (*SendFlowController)(nil)
	if len(flow) > 0 {
		f = flow[0]
	}
	if f == nil {
		f = NewSendFlowController(DefaultInitialWindowSize, DefaultMaxFrameSize)
	}
	return &Scheduler{
		flow:          f,
		maxConcurrent: maxConcurrentStreams,
		admitted:      make(map[uint32]*scheduledStream),
		wake:          make(chan struct{}, 1),
	}
}

// Flow returns the scheduler's send-flow controller.
func (s *Scheduler) Flow() *SendFlowController {
	return s.flow
}

// SetMaxConcurrentStreams updates the admission limit. Existing streams are
// never evicted; the new limit applies to subsequent Admit calls.
func (s *Scheduler) SetMaxConcurrentStreams(limit uint32) {
	s.mu.Lock()
	s.maxConcurrent = limit
	s.mu.Unlock()
}

// MaxConcurrentStreams returns the current admission limit. Zero means
// unlimited.
func (s *Scheduler) MaxConcurrentStreams() uint32 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.maxConcurrent
}

// Admit registers a stream and assigns it a WRR weight (default 1). It returns
// a TooManyStreamsError when the active-stream limit is reached.
func (s *Scheduler) Admit(streamID uint32, weight ...int) error {
	if streamID == 0 {
		return fmt.Errorf("%w: stream id 0 is reserved for the connection", ErrInvalidArgument)
	}
	w := 1
	if len(weight) > 0 {
		w = weight[0]
	}
	if w <= 0 {
		w = 1
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSchedulerClosed
	}
	if _, exists := s.admitted[streamID]; exists {
		return fmt.Errorf("%w: %d", ErrStreamExists, streamID)
	}
	if s.maxConcurrent > 0 && uint32(len(s.admitted)) >= s.maxConcurrent {
		return &TooManyStreamsError{StreamID: streamID, Limit: s.maxConcurrent}
	}
	if _, exists := s.flow.StreamWindow(streamID); !exists {
		if err := s.flow.OpenStream(streamID); err != nil {
			return err
		}
	}
	s.admitted[streamID] = &scheduledStream{id: streamID, weight: int64(w)}
	s.order = append(s.order, streamID)
	return nil
}

// SetWeight changes a stream's WRR weight. Non-positive values are treated as
// 1.
func (s *Scheduler) SetWeight(streamID uint32, weight int) error {
	if weight <= 0 {
		weight = 1
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.admitted[streamID]
	if !ok {
		return fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	st.weight = int64(weight)
	return nil
}

// CloseStream removes a stream from admission and discards queued DATA. It also
// removes the stream from the send-flow controller.
func (s *Scheduler) CloseStream(streamID uint32) {
	s.mu.Lock()
	s.removeStreamLocked(streamID)
	s.flow.CloseStream(streamID)
	s.signalLocked()
	s.mu.Unlock()
}

func (s *Scheduler) removeStreamLocked(streamID uint32) {
	if _, ok := s.admitted[streamID]; !ok {
		return
	}
	delete(s.admitted, streamID)
	for i, id := range s.order {
		if id == streamID {
			copy(s.order[i:], s.order[i+1:])
			s.order[len(s.order)-1] = 0
			s.order = s.order[:len(s.order)-1]
			return
		}
	}
}

// ActiveStreams returns the number of admitted streams.
func (s *Scheduler) ActiveStreams() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.admitted)
}

// EnqueueData appends payload bytes to a stream's DATA queue. The scheduler
// slices the bytes into frames according to the connection window, stream
// window, and SETTINGS_MAX_FRAME_SIZE.
func (s *Scheduler) EnqueueData(streamID uint32, payload []byte) error {
	if len(payload) == 0 {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSchedulerClosed
	}
	st, ok := s.admitted[streamID]
	if !ok {
		return fmt.Errorf("%w: %d", ErrUnknownStream, streamID)
	}
	st.chunks = append(st.chunks, append([]byte(nil), payload...))
	s.signalLocked()
	return nil
}

// EnqueueControl queues a control frame. Only PING, SETTINGS, RST_STREAM, and
// WINDOW_UPDATE are accepted; DATA must use EnqueueData so that flow control is
// enforced.
func (s *Scheduler) EnqueueControl(frame Frame) error {
	if !frame.Type.IsControl() {
		return fmt.Errorf("%w: frame type %d is not a control frame", ErrInvalidArgument, frame.Type)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrSchedulerClosed
	}
	s.control = append(s.control, frame.Clone())
	s.signalLocked()
	return nil
}

// Next blocks until a frame is ready or ctx is done. Scheduled control frames
// are returned before any DATA. A DATA frame is emitted only when its stream
// and the connection both have positive credit.
func (s *Scheduler) Next(ctx context.Context) (Frame, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	for {
		s.mu.Lock()
		if s.closed {
			s.mu.Unlock()
			return Frame{}, ErrSchedulerClosed
		}
		if frame, ok := s.popControlLocked(); ok {
			s.mu.Unlock()
			return frame, nil
		}
		if frame, ok := s.nextDataLocked(); ok {
			s.mu.Unlock()
			return frame, nil
		}
		s.mu.Unlock()

		select {
		case <-ctx.Done():
			return Frame{}, ctx.Err()
		case <-s.wake:
		}
	}
}

// TryNext is the non-blocking form of Next.
func (s *Scheduler) TryNext() (Frame, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return Frame{}, false, ErrSchedulerClosed
	}
	if frame, ok := s.popControlLocked(); ok {
		return frame, true, nil
	}
	if frame, ok := s.nextDataLocked(); ok {
		return frame, true, nil
	}
	return Frame{}, false, nil
}

func (s *Scheduler) popControlLocked() (Frame, bool) {
	if len(s.control) == 0 {
		return Frame{}, false
	}
	frame := s.control[0]
	s.control[0] = Frame{}
	s.control = s.control[1:]
	if frame.Type == FrameRSTStream {
		s.removeStreamLocked(frame.StreamID)
		s.flow.CloseStream(frame.StreamID)
	}
	return frame, true
}

func (s *Scheduler) nextDataLocked() (Frame, bool) {
	if len(s.admitted) == 0 || s.flow.ConnectionWindow() <= 0 {
		return Frame{}, false
	}

	type candidate struct {
		stream *scheduledStream
		avail  int
	}
	candidates := make([]candidate, 0, len(s.admitted))
	var totalWeight int64
	for _, id := range s.order {
		st := s.admitted[id]
		if st == nil {
			continue
		}
		if len(st.chunks) == 0 {
			continue
		}
		avail := s.flow.Available(st.id)
		if avail <= 0 {
			if window, ok := s.flow.StreamWindow(st.id); ok && window <= 0 {
				st.suspended = true
			}
			continue
		}
		st.suspended = false
		totalWeight += st.weight
		candidates = append(candidates, candidate{stream: st, avail: avail})
	}
	if len(candidates) == 0 {
		return Frame{}, false
	}

	for i := range candidates {
		candidates[i].stream.current += candidates[i].stream.weight
	}
	chosen := 0
	for i := 1; i < len(candidates); i++ {
		if candidates[i].stream.current > candidates[chosen].stream.current {
			chosen = i
		}
	}
	st := candidates[chosen].stream
	st.current -= totalWeight

	want := len(st.chunks[0])
	if want > candidates[chosen].avail {
		want = candidates[chosen].avail
	}
	granted, err := s.flow.Grant(st.id, want)
	if err != nil || granted <= 0 {
		st.current += totalWeight - st.weight
		if errors.Is(err, ErrUnknownStream) || errors.Is(err, ErrStreamClosed) {
			s.removeStreamLocked(st.id)
			return Frame{}, false
		}
		if window, ok := s.flow.StreamWindow(st.id); ok && window <= 0 {
			st.suspended = true
		}
		return Frame{}, false
	}

	front := st.chunks[0]
	payload := append([]byte(nil), front[:granted]...)
	if granted == len(front) {
		st.chunks[0] = nil
		st.chunks = st.chunks[1:]
	} else {
		st.chunks[0] = front[granted:]
	}
	return DataFrame(st.id, payload), true
}

// OnWindowUpdate applies an incoming WINDOW_UPDATE to the flow controller,
// wakes suspended streams whose credit became positive, and signals the
// scheduler. streamID 0 updates the connection window.
func (s *Scheduler) OnWindowUpdate(streamID, increment uint32) error {
	if err := s.flow.UpdateWindow(streamID, increment); err != nil {
		return err
	}
	s.mu.Lock()
	if streamID == 0 {
		for _, st := range s.admitted {
			if window, ok := s.flow.StreamWindow(st.id); ok && window > 0 {
				st.suspended = false
			}
		}
	} else if st, ok := s.admitted[streamID]; ok {
		if window, ok := s.flow.StreamWindow(streamID); ok && window > 0 {
			st.suspended = false
		}
	}
	s.signalLocked()
	s.mu.Unlock()
	return nil
}

// OnInitialWindowSize applies a peer SETTINGS_INITIAL_WINDOW_SIZE change to all
// admitted/open streams and resumes those whose send windows became positive.
func (s *Scheduler) OnInitialWindowSize(size uint32) error {
	if err := s.flow.UpdateInitialWindowSize(size); err != nil {
		return err
	}
	s.mu.Lock()
	for _, st := range s.admitted {
		if window, ok := s.flow.StreamWindow(st.id); ok && window > 0 {
			st.suspended = false
		}
	}
	s.signalLocked()
	s.mu.Unlock()
	return nil
}

// Wake re-evaluates suspended streams. Call it after changing flow-control
// state directly on Flow instead of through OnWindowUpdate or
// OnInitialWindowSize.
func (s *Scheduler) Wake() {
	s.mu.Lock()
	for _, st := range s.admitted {
		if window, ok := s.flow.StreamWindow(st.id); ok && window > 0 &&
			s.flow.Available(st.id) > 0 {
			st.suspended = false
		}
	}
	s.signalLocked()
	s.mu.Unlock()
}

func (s *Scheduler) signalLocked() {
	select {
	case s.wake <- struct{}{}:
	default:
	}
}

// Suspended reports whether a stream is currently parked because its send
// window is non-positive.
func (s *Scheduler) Suspended(streamID uint32) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.admitted[streamID]
	return ok && st.suspended
}

// QueuedData returns the number of payload bytes still waiting for a stream.
func (s *Scheduler) QueuedData(streamID uint32) int {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.admitted[streamID]
	if !ok {
		return 0
	}
	n := 0
	for _, chunk := range st.chunks {
		n += len(chunk)
	}
	return n
}

// Close stops the scheduler and unblocks Next.
func (s *Scheduler) Close() {
	s.mu.Lock()
	s.closed = true
	s.signalLocked()
	s.mu.Unlock()
}
