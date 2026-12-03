package resize

import (
	"fmt"
	"sync/atomic"
	"time"
)

// transitionTable declares the legal Status.Resize transitions for one attempt.
// The coordinator drives the FSM; illegal transitions are programming errors and
// are rejected rather than silently corrupting the coordination view.
var transitionTable = map[ResizePhase]map[ResizePhase]bool{
	"": {
		PhaseProposed: true,
	},
	PhaseProposed: {
		PhaseDeferred:   true, // capacity oversell -> priority queue
		PhaseInProgress: true, // admission passed -> execution
		PhaseInfeasible: true, // immutable/QoS/spec hard rejection
	},
	PhaseDeferred: {
		PhaseDeferred:   true, // re-evaluation still cannot fit (reason refresh)
		PhaseInProgress: true, // woken by a release and admitted
		PhaseInfeasible: true, // validation no longer holds
	},
	PhaseInProgress: {
		PhaseCompleted:  true, // all steps committed
		PhaseRolledBack: true, // safety precheck or runtime failure compensated
		PhaseInfeasible: true,
	},
	PhaseCompleted:  {},
	PhaseInfeasible: {},
	PhaseRolledBack: {},
}

// CanTransition reports whether moving from -> to is legal.
func CanTransition(from, to ResizePhase) bool {
	next, ok := transitionTable[from]
	if !ok {
		return false
	}
	return next[to]
}

// Transition records one state change.
type Transition struct {
	From   ResizePhase `json:"from"`
	To     ResizePhase `json:"to"`
	Reason Reason      `json:"reason"`
	At     time.Time   `json:"at"`
}

// ResizeFSM is the per-attempt state machine. It is not safe for concurrent
// use by itself; the Manager serializes all access.
type ResizeFSM struct {
	phase   ResizePhase
	history []Transition
	clock   func() time.Time
}

// NewResizeFSM creates an FSM in the initial empty phase.
func NewResizeFSM(clock func() time.Time) *ResizeFSM {
	if clock == nil {
		clock = time.Now
	}
	return &ResizeFSM{clock: clock}
}

// Phase returns the current phase.
func (f *ResizeFSM) Phase() ResizePhase { return f.phase }

// History returns a copy of the transition history.
func (f *ResizeFSM) History() []Transition {
	out := make([]Transition, len(f.history))
	copy(out, f.history)
	return out
}

// Transition validates and applies a phase transition.
func (f *ResizeFSM) Transition(to ResizePhase, reason Reason) error {
	if !CanTransition(f.phase, to) {
		return fmt.Errorf("resize fsm: illegal transition %q -> %q (reason=%q)", f.phase, to, reason)
	}
	f.history = append(f.history, Transition{From: f.phase, To: to, Reason: reason, At: f.clock()})
	f.phase = to
	return nil
}

// attemptSeq generates process-local monotonic attempt IDs / queue tie-breaks.
var attemptSeq uint64

func nextAttemptID() string {
	n := atomic.AddUint64(&attemptSeq, 1)
	return fmt.Sprintf("resize-%d", n)
}

// queueSeq generates monotonic FIFO tie-break sequence numbers.
var queueSeq uint64

func nextQueueSeq() uint64 { return atomic.AddUint64(&queueSeq, 1) }
