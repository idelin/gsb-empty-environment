package iscsi

import (
	"sync"
	"time"
)

// DefaultTaskTimeout is the default ERL2 recovery window (Time2Wait) after
// which suspended tasks that were not reassigned are aborted.
const DefaultTaskTimeout = 30 * time.Second

// Session is the target-side scheduling core of one iSCSI session. All
// connections of the session share a single CmdSN window; each connection
// owns an independent StatSN sequence. Session is safe for concurrent use
// by multiple connection receive loops.
type Session struct {
	mu sync.Mutex

	// Session-wide command window (RFC 7143 3.2.2.1). All 32-bit
	// arithmetic on these values follows RFC 1982.
	expCmdSN uint32              // next CmdSN the SCSI layer expects
	maxCmdSN uint32              // highest CmdSN the initiator may send
	ooo      map[uint32]*Command // resequencing queue keyed by CmdSN

	// deliver hands commands to the upstream SCSI layer in strict CmdSN
	// order. It is invoked with the session lock held and must not call
	// back into the Session.
	deliver func(*Command)

	conns map[uint16]*Connection
	tasks map[uint32]*Task // in-flight tasks keyed by ITT

	taskTimeout time.Duration
	now         func() time.Time
}

// Option customizes a Session.
type Option func(*Session)

// WithTaskTimeout sets the ERL2 recovery timeout for suspended tasks.
func WithTaskTimeout(d time.Duration) Option {
	return func(s *Session) { s.taskTimeout = d }
}

// WithClock overrides the time source (used by tests).
func WithClock(now func() time.Time) Option {
	return func(s *Session) { s.now = now }
}

// NewSession creates a session whose command window starts at expCmdSN with
// room for windowSize commands, i.e. MaxCmdSN = expCmdSN + windowSize - 1.
// deliver receives commands in strict CmdSN order (Immediate commands are
// delivered as they arrive); it may be nil.
func NewSession(deliver func(*Command), expCmdSN, windowSize uint32, opts ...Option) *Session {
	s := &Session{
		expCmdSN:    expCmdSN,
		maxCmdSN:    expCmdSN + windowSize - 1,
		ooo:         make(map[uint32]*Command),
		deliver:     deliver,
		conns:       make(map[uint16]*Connection),
		tasks:       make(map[uint32]*Task),
		taskTimeout: DefaultTaskTimeout,
		now:         time.Now,
	}
	for _, opt := range opts {
		opt(s)
	}
	return s
}

// ExpCmdSN returns the next expected command sequence number.
func (s *Session) ExpCmdSN() uint32 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.expCmdSN
}

// MaxCmdSN returns the maximum acceptable command sequence number.
func (s *Session) MaxCmdSN() uint32 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.maxCmdSN
}

// PendingOOO returns the number of commands held in the resequencing queue.
func (s *Session) PendingOOO() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.ooo)
}

// Submit ingests a command PDU arriving on any connection of the session.
//
// Immediate commands (I=1) bypass the CmdSN window entirely: they are
// delivered at once, may cross an out-of-order gap, and never advance
// ExpCmdSN.
//
// Non-immediate commands must fall inside [ExpCmdSN, MaxCmdSN]. PDUs with
// an expired or duplicate CmdSN are silently discarded (ErrDuplicateCmdSN);
// PDUs beyond MaxCmdSN are silently discarded (ErrCmdSNOutsideWindow). In
// both cases the window and the resequencing queue are left untouched.
// Commands ahead of ExpCmdSN are queued until the gap fills, then delivered
// to the SCSI layer in strictly consecutive CmdSN order.
func (s *Session) Submit(cmd *Command) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	if cmd.Immediate {
		s.deliverLocked(cmd)
		return nil
	}

	if SerialLess(cmd.CmdSN, s.expCmdSN) {
		return ErrDuplicateCmdSN
	}
	if SerialGreater(cmd.CmdSN, s.maxCmdSN) {
		return ErrCmdSNOutsideWindow
	}
	if _, dup := s.ooo[cmd.CmdSN]; dup {
		return ErrDuplicateCmdSN
	}

	s.ooo[cmd.CmdSN] = cmd
	s.drainLocked()
	return nil
}

// drainLocked delivers every command that has become contiguous with
// ExpCmdSN, advancing the window. The window slides forward by one credit
// for each command consumed by the SCSI layer.
func (s *Session) drainLocked() {
	for {
		cmd, ok := s.ooo[s.expCmdSN]
		if !ok {
			return
		}
		delete(s.ooo, s.expCmdSN)
		s.deliverLocked(cmd)
		s.expCmdSN++
		s.maxCmdSN++
	}
}

// deliverLocked hands a command to the upstream SCSI layer and tracks it as
// an in-flight task on its arrival connection.
func (s *Session) deliverLocked(cmd *Command) {
	if _, ok := s.tasks[cmd.ITT]; !ok {
		s.tasks[cmd.ITT] = &Task{
			ITT:   cmd.ITT,
			CID:   cmd.CID,
			State: TaskActive,
		}
	}
	if s.deliver != nil {
		s.deliver(cmd)
	}
}

// UpdateMaxCmdSN raises (or lowers) the advertised window edge, e.g. when
// the target grants additional command credits. The value is applied with
// RFC 1982 semantics.
func (s *Session) UpdateMaxCmdSN(maxCmdSN uint32) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.maxCmdSN = maxCmdSN
}
