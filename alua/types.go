package alua

import (
	"context"
	"time"
)

// Request is one block I/O request submitted to the multipath Manager.
//
// LBA is the logical block address and Length is the count of blocks; the
// package only reasons about the half-open interval [LBA, LBA+Length) for
// overlap ordering and does not interpret the device sector size. Data is
// the write payload for OpWrite (and may be nil for OpRead). The Manager
// assigns ID when it is zero and updates Attempt before each dispatch.
type Request struct {
	ID     uint64
	Op     Op
	LBA    int64
	Length int64
	Data   []byte

	// Attempt is the 1-based dispatch attempt for this request. It is set by
	// the Manager and should not be set by callers.
	Attempt int
}

// Overlaps reports whether the LBA ranges of the two requests intersect.
func (r *Request) Overlaps(other *Request) bool {
	if r == nil || other == nil || r.Length <= 0 || other.Length <= 0 {
		return false
	}
	return r.LBA < other.LBA+other.Length && other.LBA < r.LBA+r.Length
}

// Result is the terminal outcome of a Request.
type Result struct {
	RequestID uint64
	PathID    string
	PGID      int
	Tier      RouteTier
	Attempts  int
	// Data contains read payload for OpRead; nil for writes.
	Data []byte
}

// Backend is the transport/adapter boundary between the ALUA state machine
// and a concrete host block transport. Implementations must be safe for
// concurrent use because the Manager dispatches non-overlapping requests in
// parallel goroutines.
//
// Errors returned by Dispatch/Probe should be classified with
// NewTransportError / NewALUAStateChangedSense (or wrap the package
// sentinels). Plain errors are treated as fatal.
type Backend interface {
	// Dispatch executes one I/O request on the given path.
	Dispatch(ctx context.Context, pathID string, req *Request) (*Result, error)
	// Probe performs a path liveness check (e.g. SCSI TEST UNIT READY or
	// an iSCSI NOP-out). A nil error means the link/path is healthy.
	Probe(ctx context.Context, pathID string) error
	// STPG issues a SCSI SET TARGET PORT GROUPS command requesting pgID to
	// enter want (normally StateOptimized) and waits for the command to be
	// accepted; state convergence is observed via States.
	STPG(ctx context.Context, pgID int, want State) error
	// States returns the currently reported ALUA state for every target port
	// group known to the array.
	States(ctx context.Context) (map[int]State, error)
}

// PathConfig registers one host path (one redundant link) to a target port
// group. Multiple paths may share the same PGID (multiple fabrics/sessions
// to one controller).
type PathConfig struct {
	// ID is the unique stable path identifier (e.g. "fc-0x5001...:0" or
	// "iscsi-10.0.0.1:3260").
	ID string
	// PGID is the target port group ID advertised by the array.
	PGID int
	// State is the initially reported ALUA state of the port group.
	State State
	// Preferred marks the preferred/failback owner controller (typically the
	// controller that normally owns the LUN). It breaks ties among equally
	// ranked paths and is the target of explicit Failback.
	Preferred bool
}

// Path is the runtime snapshot of a registered path.
type Path struct {
	ID        string
	PGID      int
	State     State
	Preferred bool
	// LinkUp is the damped probe/link health used by routing. It is false
	// while the dampener declares the path down or quarantined.
	LinkUp bool
}

// Decision is the result of a routing selection without dispatching.
type Decision struct {
	// OK is true when a routable path was selected.
	OK bool
	// PathID is the selected path (empty when OK is false).
	PathID string
	// PGID is the selected path's port group.
	PGID int
	// Tier is the selected priority tier.
	Tier RouteTier
	// Reason is one of the Reason* constants.
	Reason string
}

// Config tunes the Manager. All zero values are replaced with safe defaults.
type Config struct {
	// Clock injects the time source for damping windows. Defaults to
	// SystemClock.
	Clock Clock
	// Damp configures probe flap suppression.
	Damp DampConfig
	// QueueTimeout bounds how long a request may wait (including retries and
	// failover replay) before Submit returns ErrQueueTimeout. Zero means no
	// package-level timeout; the caller context still applies.
	QueueTimeout time.Duration
	// TransitionGrace is the short convergence window waited when an
	// Optimized-tier port group is observed Transitioning/Unavailable while
	// an Active/Non-Optimized path is available. The scheduler queues for at
	// most this long for the Optimized group to return (ALUA UA/state-change
	// convergence) before applying the Non-Optimized fallback. Zero disables
	// the grace and falls back immediately; the default is 250ms.
	TransitionGrace time.Duration
	// SwitchTimeout bounds one STPG + state-convergence failover cycle.
	SwitchTimeout time.Duration
	// STPGPollInterval is the interval between Backend.States convergence
	// polls during a switch.
	STPGPollInterval time.Duration
	// MaxAttempts is the maximum dispatch attempts per request before it is
	// terminated with ErrRetryExhausted.
	MaxAttempts int
}

func (c Config) withDefaults() Config {
	c.Damp = c.Damp.withDefaults()
	if c.Clock == nil {
		c.Clock = SystemClock{}
	}
	if c.TransitionGrace == 0 {
		c.TransitionGrace = 250 * time.Millisecond
	}
	if c.SwitchTimeout <= 0 {
		c.SwitchTimeout = 5 * time.Second
	}
	if c.STPGPollInterval <= 0 {
		c.STPGPollInterval = 10 * time.Millisecond
	}
	if c.MaxAttempts <= 0 {
		c.MaxAttempts = 16
	}
	return c
}

// EventType enumerates Manager observable events.
type EventType uint8

const (
	// EventQueued is emitted when a request enters the ordered queue.
	EventQueued EventType = iota
	// EventRoute is emitted when a request is assigned a path/tier.
	EventRoute
	// EventDispatch is emitted immediately before a backend dispatch.
	EventDispatch
	// EventRetry is emitted after a failed attempt that will be replayed.
	EventRetry
	// EventSTPG is emitted around an explicit STPG command attempt.
	EventSTPG
	// EventFailover is emitted when a switch cycle starts/finishes.
	EventFailover
	// EventStateChange is emitted when a port group ALUA state is updated.
	EventStateChange
	// EventPathHealth is emitted when damped path link state toggles.
	EventPathHealth
	// EventQuarantine is emitted when flap damping quarantines a path.
	EventQuarantine
	// EventCompleted is emitted when a request completes successfully.
	EventCompleted
	// EventFailed is emitted when a request terminates with an error.
	EventFailed
	// EventQueueTimeout is emitted when a queued request hits QueueTimeout.
	EventQueueTimeout
)

// Event is an observable state-machine transition. Events are delivered to
// the buffered channel returned by Manager.Events; the channel is best-effort
// with a large buffer and never blocks the data path.
type Event struct {
	Type      EventType
	Time      time.Time
	RequestID uint64
	PathID    string
	PGID      int
	State     State
	Tier      RouteTier
	Attempt   int
	Reason    string
	Err       error
}

// Stats is a point-in-time snapshot of Manager counters and queue depths.
type Stats struct {
	Submitted         int64
	Completed         int64
	Failed            int64
	Timeouts          int64
	Retries           int64
	Dispatched        int64
	STPGCalls         int64
	FailoverCycles    int64
	PathDowns         int64
	PathRecoveries    int64
	Quarantines       int64
	RouteOptimized    int64
	RouteNonOptimized int64
	QueueDepth        int
	ActiveDepth       int
	EventDropped      int64
}
