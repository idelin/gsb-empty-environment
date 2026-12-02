package rsocket

import (
	"fmt"
	"io"
	"sync"
	"time"
)

// maxCredit is the largest legal Request-N credit (signed 31 bit positive).
const maxCredit int64 = 0x7FFFFFFF

const defaultBufferedPayloads = 64

func nowMillis() int64 { return time.Now().UnixMilli() }

// Role identifies which side of an RSocket connection a Session represents.
type Role uint8

const (
	// RoleClient allocates odd, monotonically increasing stream ids.
	RoleClient Role = 1
	// RoleServer allocates even, monotonically increasing stream ids.
	RoleServer Role = 2
)

// String returns "client" or "server".
func (r Role) String() string {
	switch r {
	case RoleClient:
		return "client"
	case RoleServer:
		return "server"
	default:
		return "unknown"
	}
}

// Options configures a Session.
type Options struct {
	Role                Role
	Writer              io.Writer
	MTU                 int
	LeaseEnabled        bool
	Clock               Clock
	MaxBufferedPayloads int
}

type pendingMessage struct {
	metadata []byte
	data     []byte
	complete bool
}

type streamState struct {
	id            uint32
	initiatedByMe bool
	// sendCredit bounds data payloads this endpoint may send; it is increased
	// by received REQUEST_N frames.
	sendCredit int64
	// receiveCredit bounds data payloads the peer may send to this endpoint;
	// it is increased by REQUEST_N frames this endpoint sends.
	receiveCredit int64
	pending       []pendingMessage
}

// Session is the per connection RSocket flow control and frame state machine.
type Session struct {
	mu          sync.Mutex
	role        Role
	w           io.Writer
	frag        *Fragmenter
	reasm       *Reassembler
	clock       Clock
	leaseOn     bool
	lease       *LeaseState
	streams     map[uint32]*streamState
	nextLocalID uint32
	lastRemote  uint32
	setup       *SetupFrame
	maxBuffered int
	closed      bool
}

// NewSession constructs a Session.
func NewSession(opts Options) (*Session, error) {
	if opts.Writer == nil {
		return nil, fmt.Errorf("rsocket: options.Writer is required")
	}
	if opts.Role != RoleClient && opts.Role != RoleServer {
		return nil, fmt.Errorf("rsocket: invalid role %d", opts.Role)
	}
	clock := opts.Clock
	if clock == nil {
		clock = realClock
	}
	var frag *Fragmenter
	if opts.MTU > 0 {
		f, err := NewFragmenter(opts.MTU)
		if err != nil {
			return nil, err
		}
		frag = f
	}
	maxBuf := opts.MaxBufferedPayloads
	if maxBuf <= 0 {
		maxBuf = defaultBufferedPayloads
	}
	s := &Session{
		role:        opts.Role,
		w:           opts.Writer,
		frag:        frag,
		reasm:       NewReassembler(),
		clock:       clock,
		leaseOn:     opts.LeaseEnabled,
		streams:     make(map[uint32]*streamState),
		maxBuffered: maxBuf,
	}
	if opts.Role == RoleClient {
		s.nextLocalID = 1
	} else {
		s.nextLocalID = 2
	}
	if opts.LeaseEnabled {
		s.lease = NewLeaseState(clock)
	}
	return s, nil
}

// Role returns the session role.
func (s *Session) Role() Role { return s.role }

// LeaseEnabled reports whether lease mode is active.
func (s *Session) LeaseEnabled() bool { return s.leaseOn }

// Lease returns the lease bookkeeping.
func (s *Session) Lease() *LeaseState { return s.lease }

// Reassembler exposes the per stream fragment reassembler.
func (s *Session) Reassembler() *Reassembler { return s.reasm }

// Setup returns the last SETUP frame observed on the connection.
func (s *Session) Setup() *SetupFrame {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.setup
}

// ActiveStreams returns the number of live stream states.
func (s *Session) ActiveStreams() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.streams)
}

// StreamCredit returns the current send credit for a stream.
func (s *Session) StreamCredit(id uint32) (int64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.streams[id]
	if !ok {
		return 0, false
	}
	return st.sendCredit, true
}

// StreamReceiveCredit returns the remaining credit granted to the peer for
// sending data on this stream.
func (s *Session) StreamReceiveCredit(id uint32) (int64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.streams[id]
	if !ok {
		return 0, false
	}
	return st.receiveCredit, true
}

// BufferedCount returns the number of payloads queued by backpressure.
func (s *Session) BufferedCount(id uint32) (int, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.streams[id]
	if !ok {
		return 0, false
	}
	return len(st.pending), true
}

// Close marks the session closed and releases all stream state.
func (s *Session) Close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.closed = true
	s.streams = make(map[uint32]*streamState)
	s.reasm.Reset()
	return nil
}

func (s *Session) remoteParity() uint32 {
	if s.role == RoleClient {
		return 0
	}
	return 1
}

func (s *Session) checkRemoteID(id uint32) error {
	if id == 0 || id > maxStreamID {
		return fmt.Errorf("%w: id=%d", ErrIllegalStream, id)
	}
	if id&1 != s.remoteParity() {
		return fmt.Errorf("%w: %s expects %s stream ids, got %d",
			ErrIllegalStream, s.role, parityName(s.remoteParity()), id)
	}
	if id <= s.lastRemote {
		return fmt.Errorf("%w: remote id %d must be greater than %d",
			ErrIllegalStream, id, s.lastRemote)
	}
	s.lastRemote = id
	return nil
}

func parityName(p uint32) string {
	if p == 1 {
		return "odd"
	}
	return "even"
}

func (s *Session) allocateStream(initiatedByMe bool, initialSend, initialReceive int64) (*streamState, error) {
	id := s.nextLocalID
	if id > maxStreamID {
		return nil, fmt.Errorf("%w: stream id space exhausted", ErrIllegalStream)
	}
	s.nextLocalID += 2
	st := &streamState{
		id:            id,
		initiatedByMe: initiatedByMe,
		sendCredit:    initialSend,
		receiveCredit: initialReceive,
	}
	s.streams[id] = st
	return st, nil
}

func (s *Session) admitLeaseLocked() error {
	if !s.leaseOn {
		return nil
	}
	return s.lease.Admit()
}

func addCredit(current int64, n uint32) (int64, error) {
	if n == 0 {
		return current, ErrZeroRequestN
	}
	if current > maxCredit-int64(n) {
		return current, ErrCreditOverflow
	}
	return current + int64(n), nil
}

func (s *Session) writeLocked(f Frame) error {
	if s.closed {
		return ErrSessionClosed
	}
	if s.frag != nil && isFragmentable(f.frameType()) {
		wires, err := s.frag.Fragment(f)
		if err != nil {
			return err
		}
		for _, wire := range wires {
			if _, err := s.w.Write(wire); err != nil {
				return err
			}
		}
		return nil
	}
	wire, err := EncodeFrame(f)
	if err != nil {
		return err
	}
	_, err = s.w.Write(wire)
	return err
}

func isFragmentable(t FrameType) bool {
	return t == TypeRequestResponse || t == TypeRequestStream ||
		t == TypeRequestChannel || t == TypePayload
}

// WriteFrame sends an arbitrary already built frame through the writer.
func (s *Session) WriteFrame(f Frame) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.writeLocked(f)
}

func clone(b []byte) []byte {
	if b == nil {
		return nil
	}
	return append([]byte(nil), b...)
}
