package apf

import (
	"errors"
	"time"
)

// SubjectKind identifies the kind of a FlowSchema subject.
type SubjectKind string

const (
	// SubjectUser matches a request authenticated as a named user.
	SubjectUser SubjectKind = "User"
	// SubjectGroup matches a request whose user belongs to a named group.
	SubjectGroup SubjectKind = "Group"
	// SubjectServiceAccount matches a Kubernetes service account by namespace/name.
	SubjectServiceAccount SubjectKind = "ServiceAccount"
)

// DistinguisherType selects how a FlowDistinguisher string is derived.
type DistinguisherType string

const (
	// DistinguisherByUser uses the request username as the flow key.
	DistinguisherByUser DistinguisherType = "ByUser"
	// DistinguisherByNamespace uses the request namespace as the flow key.
	DistinguisherByNamespace DistinguisherType = "ByNamespace"
	// DistinguisherNone yields the empty flow key (all requests share a flow).
	DistinguisherNone DistinguisherType = ""
)

// RequestState is the lifecycle state of an admitted request.
type RequestState string

const (
	// StateWaiting is queued in a shard awaiting seats.
	StateWaiting RequestState = "Waiting"
	// StateRunning has been dispatched and occupies seats.
	StateRunning RequestState = "Running"
	// StateCompleted finished its estimated (or manual) work and released seats.
	StateCompleted RequestState = "Completed"
	// StateEvicted was removed because its MaxQueueWait elapsed.
	StateEvicted RequestState = "Evicted"
	// StatePreempted was reclaimed by a higher-priority level and is requeued.
	StatePreempted RequestState = "Preempted"
	// StateRejected was refused at admission (queue full / no matching schema).
	StateRejected RequestState = "Rejected"
)

// Terminal reports whether the state will not change again without requeue.
func (s RequestState) Terminal() bool {
	return s == StateCompleted || s == StateEvicted || s == StateRejected
}

// RejectReason classifies an admission or eviction outcome.
type RejectReason string

const (
	ReasonNoFlowSchema  RejectReason = "NoFlowSchema"
	ReasonQueueFull     RejectReason = "QueueFull"
	ReasonInvalidConfig RejectReason = "InvalidConfig"
	ReasonTimeout       RejectReason = "QueueTimeout"
	ReasonPreempted     RejectReason = "Preempted"
	ReasonSeatOversize  RejectReason = "SeatWidthExceedsCapacity"
)

// Sentinel errors. Callers can use errors.Is to detect the class of failure.
var (
	// ErrNoFlowSchema is returned when no FlowSchema matches and no default level is set.
	ErrNoFlowSchema = errors.New("apf: no FlowSchema matches the request")
	// ErrQueueFull is returned when every shard in the flow's hand is at QueueLengthLimit.
	ErrQueueFull = errors.New("apf: shard queues in the flow hand are full")
	// ErrInvalidConfig is returned for inconsistent scheduler configuration.
	ErrInvalidConfig = errors.New("apf: invalid configuration")
	// ErrNotFound is returned when a handle id is unknown.
	ErrNotFound = errors.New("apf: unknown request handle")
	// ErrSeatWidthExceedsCapacity is returned when a request's width exceeds
	// the level's nominal seats plus its maximum borrowing CL.
	ErrSeatWidthExceedsCapacity = errors.New("apf: request seat width exceeds level seat capacity")
)

// AdmissionError describes a request that could not be admitted.
type AdmissionError struct {
	// Reason is the machine-readable rejection class.
	Reason RejectReason
	// Err is the wrapped sentinel error (may be nil).
	Err error
	// FlowSchema is the schema that matched, if any.
	FlowSchema string
	// PriorityLevel is the resolved level, if any.
	PriorityLevel string
	// Distinguisher is the computed flow key, if any.
	Distinguisher string
	// QueueIndex is the selected shard, if selection happened.
	QueueIndex int
}

func (e *AdmissionError) Error() string {
	if e.Err != nil {
		return "apf: admission rejected (" + string(e.Reason) + "): " + e.Err.Error()
	}
	return "apf: admission rejected (" + string(e.Reason) + ")"
}

// Unwrap exposes the wrapped sentinel for errors.Is.
func (e *AdmissionError) Unwrap() error { return e.Err }

// Subject is one principal alternative inside a FlowSchema rule.
type Subject struct {
	// Kind is User, Group or ServiceAccount.
	Kind SubjectKind
	// Name is the user name, group name or service-account name.
	// The special value "*" matches every principal of the kind.
	Name string
	// Namespace is the service-account namespace (ServiceAccount only).
	Namespace string
}

// ResourceRule matches structured Kubernetes resource requests. Every list is
// an OR over its entries; an empty list imposes no constraint. Exact values
// are matched, with "*" as the APF-compatible wildcard.
type ResourceRule struct {
	APIGroups  []string
	Resources  []string
	Verbs      []string
	Namespaces []string
}

// NonResourceRule matches non-resource URL paths such as /healthz.
type NonResourceRule struct {
	// Paths are exact URL paths; "*" matches every path.
	Paths []string
}

// PolicyRule is one rule inside a FlowSchema. A request matches the rule when
// it matches at least one Subject and the request's resource/non-resource
// branch matches at least one corresponding rule entry.
type PolicyRule struct {
	Subjects         []Subject
	ResourceRules    []ResourceRule
	NonResourceRules []NonResourceRule
}

// FlowDistinguisherMethod configures flow-key derivation for a FlowSchema.
// A nil method means the empty distinguisher.
type FlowDistinguisherMethod struct {
	Type DistinguisherType
}

// FlowSchema classifies requests and binds them to a PriorityLevel.
type FlowSchema struct {
	// Name uniquely identifies the schema (used in events and diagnostics).
	Name string
	// MatchingPrecedence orders schemas ascending; the first match wins.
	MatchingPrecedence int
	// PriorityLevel is the name of the target PriorityLevelConfig.
	PriorityLevel string
	// Rules are evaluated in order; any matching rule selects the schema.
	Rules []PolicyRule
	// Distinguisher configures the flow key; nil yields "".
	Distinguisher *FlowDistinguisherMethod
}

// QueuingConfig configures the shuffle-sharded SBFQ queue set of a level.
type QueuingConfig struct {
	// Queues is the total number of shard queues (default 16).
	Queues int
	// HandSize is the number of shards inspected per flow (default 9,
	// clamped to Queues).
	HandSize int
	// QueueLengthLimit is the maximum number of waiting requests per shard
	// (default 50). Overflow of a flow's whole hand is rejected.
	QueueLengthLimit int
	// MaxQueueWait evicts a waiting request once its virtual queue age reaches
	// this value. Zero disables eviction.
	MaxQueueWait time.Duration
	// ShardSeed seeds the deterministic shuffle permutation. Zero derives a
	// stable seed from the priority level name.
	ShardSeed uint64
	// SeatQuantum is the estimated-work duration that adds one seat when
	// deriving a request's width from WorkEstimate (default 10ms).
	SeatQuantum time.Duration
	// InitialSeats is the mandatory floor for a request's seat width
	// (default 1): every request always occupies at least its initial seat
	// allowance, giving short requests the same baseline tolerance.
	InitialSeats int
	// MaxSeatsPerRequest caps the derived/explicit seat width; zero means no
	// cap beyond the level's total capacity.
	MaxSeatsPerRequest int
}

// PriorityLevelConfig is a Limited priority level with a nominal seat budget,
// borrowing/lending percentages and its queue set.
type PriorityLevelConfig struct {
	// Name uniquely identifies the level.
	Name string
	// Priority orders preemption: a larger value is higher priority and may
	// reclaim borrowed leases held by lower-priority levels.
	Priority int
	// NominalSeats is the assured concurrency NominalCL.
	NominalSeats int
	// BorrowingLimitPercent resolves to BorrowingCL = round(NominalSeats *
	// pct / 100). It may exceed 100. Zero forbids borrowing.
	BorrowingLimitPercent int
	// LendablePercent resolves to LendableCL = round(NominalSeats * pct /
	// 100) and must be in [0,100]. Zero (the APF default) lends nothing.
	LendablePercent int
	// Queuing configures the level's shard queue set.
	Queuing QueuingConfig
}

// PriorityLevelConfiguration is the Kubernetes APF object name for
// PriorityLevelConfig; it is provided as an alias so configuration can read
// like the upstream API.
type PriorityLevelConfiguration = PriorityLevelConfig

// QueuingConfiguration is the upstream APF name for QueuingConfig.
type QueuingConfiguration = QueuingConfig

// NominalSeatsFromShares resolves nominal concurrency seats from APF
// NominalConcurrencyShares using the documented allocation formula
//
//	NominalCL = ceil(shares / totalShares * serverConcurrency)
//
// with totalShares being the sum of shares across all Limited levels and
// serverConcurrency the gateway's total inflight seat budget.
func NominalSeatsFromShares(shares, totalShares, serverConcurrency int) int {
	if shares <= 0 || totalShares <= 0 || serverConcurrency <= 0 {
		return 0
	}
	return (shares*serverConcurrency + totalShares - 1) / totalShares
}

// Request is the gateway's representation of an incoming API request.
type Request struct {
	// ID is an optional caller-assigned identifier; the scheduler assigns a
	// unique numeric id when empty.
	ID string

	// Principal identity.
	Username string
	Groups   []string

	// Explicit service-account identity (optional; SA subjects also match
	// the "system:serviceaccount:<ns>:<name>" username form).
	ServiceAccountNamespace string
	ServiceAccountName      string

	// Structured resource target.
	Verb        string
	APIGroup    string
	Resource    string
	Namespace   string
	Subresource string

	// Path is the raw request path; it is used for non-resource matching when
	// NonResourcePath is empty.
	Path string
	// NonResourcePath is the non-resource URL (e.g. "/healthz").
	NonResourcePath string

	// WorkEstimate is the expected service duration; it drives both the seat
	// width derivation and the virtual completion time. Zero defaults to 1ms.
	WorkEstimate time.Duration
	// Seats explicitly sets the occupied seat width. Zero derives width from
	// WorkEstimate via SeatQuantum and the InitialSeats floor.
	Seats int

	// Labels are carried into diagnostics only.
	Labels map[string]string
}

// IsNonResource reports whether the request targets a non-resource path. An
// explicit NonResourcePath wins; otherwise a raw Path without structured
// resource coordinates is treated as a non-resource URL.
func (r Request) IsNonResource() bool {
	if r.NonResourcePath != "" {
		return true
	}
	return r.Path != "" && r.Resource == "" && r.APIGroup == "" && r.Verb == ""
}

// NonResourceURL returns the path used for non-resource rule matching.
func (r Request) NonResourceURL() string {
	if r.NonResourcePath != "" {
		return r.NonResourcePath
	}
	return r.Path
}

// Classification is the result of FlowSchema classification.
type Classification struct {
	FlowSchemaName    string
	PriorityLevelName string
	FlowDistinguisher string
}

// EventKind enumerates scheduler lifecycle events.
type EventKind string

const (
	EventAdmitted   EventKind = "Admitted"
	EventDispatched EventKind = "Dispatched"
	EventCompleted  EventKind = "Completed"
	EventEvicted    EventKind = "EvictedTimeout"
	EventPreempted  EventKind = "Preempted"
	EventRequeued   EventKind = "Requeued"
	EventRejected   EventKind = "Rejected"
	EventBorrowed   EventKind = "Borrowed"
	EventReclaimed  EventKind = "Reclaimed"
)

// Event is one immutable scheduler observation.
type Event struct {
	// At is the virtual clock time at which the event was recorded.
	At time.Duration
	// Kind is the event class.
	Kind EventKind
	// RequestID is the scheduler-assigned numeric request id.
	RequestID uint64
	// Level is the owning PriorityLevel name.
	Level string
	// Schema is the matched FlowSchema name.
	Schema string
	// Distinguisher is the flow key.
	Distinguisher string
	// Queue is the selected shard index (-1 when not applicable).
	Queue int
	// Seats is the request's seat width for dispatch/preemption events.
	Seats int
	// Detail is a human-readable, deterministic explanation.
	Detail string
}

// HandleInfo is an immutable snapshot of one request's state.
type HandleInfo struct {
	ID                uint64
	ExternalID        string
	State             RequestState
	FlowSchema        string
	PriorityLevel     string
	FlowDistinguisher string
	QueueIndex        int
	Seats             int
	EnqueuedAt        time.Duration
	StartedAt         time.Duration
	FinishedAt        time.Duration
	// WaitDuration is StartedAt-EnqueuedAt for started requests.
	WaitDuration time.Duration
	// RunDuration is the estimated service duration for running/completed.
	RunDuration time.Duration
	// Attempts is the number of times the request has been dispatched
	// (a preempted-and-requeued request increments again).
	Attempts int
	// Reason holds the terminal/last outcome reason.
	Reason RejectReason
	// Error holds a textual failure/preemption explanation.
	Error string
}

// Terminal reports whether the request reached a terminal state.
func (h HandleInfo) Terminal() bool { return h.State.Terminal() }

// QueueInfo is a snapshot of one shard queue.
type QueueInfo struct {
	Index            int
	Waiting          int
	NextDispatchR    int64
	QueueLengthLimit int
}

// LevelInfo is a snapshot of one PriorityLevel's queue set and seat ledger.
type LevelInfo struct {
	Name                  string
	Priority              int
	NominalSeats          int
	BorrowingLimitPercent int
	LendablePercent       int
	BorrowingCL           int
	LendableCL            int

	Waiting int
	Running int
	// SeatsInUse is the total seat width held by running requests of this level.
	SeatsInUse int
	// OwnSeatsUsed is nominal-pool seats held by this level's own requests.
	OwnSeatsUsed int
	// BorrowedSeats is seats this level currently borrows from other levels.
	BorrowedSeats int
	// LentSeats is nominal seats of this level currently lent to others.
	LentSeats int

	PeakSeatsInUse int
	PeakBorrowed   int
	PeakLent       int

	VirtualR int64
	Queues   []QueueInfo
}

// Stats are aggregate counters since scheduler creation.
type Stats struct {
	Admitted          int64
	RejectedNoSchema  int64
	RejectedQueueFull int64
	RejectedOversize  int64
	Completed         int64
	EvictedTimeout    int64
	Preemptions       int64
	Requeued          int64
	Dispatched        int64
}

// Snapshot is a point-in-time view of the whole scheduler.
type Snapshot struct {
	Now    time.Duration
	Stats  Stats
	Levels []LevelInfo
	Events []Event
}

// Config configures a Scheduler.
type Config struct {
	// Schemas are the FlowSchemas to classify with (order is normalized by
	// MatchingPrecedence).
	Schemas []FlowSchema
	// Levels are the PriorityLevelConfigurations; slice order is the
	// deterministic dispatch/borrow tie-break order.
	Levels []PriorityLevelConfig
	// DefaultLevel is used when no schema matches; empty disables fallback.
	DefaultLevel string
	// EventSink, when non-nil, receives every emitted event. It must not
	// call back into the Scheduler (events are emitted under the lock).
	EventSink func(Event)
	// ManualCompletion disables automatic completion at WorkEstimate; the
	// gateway must call Complete for each running handle.
	ManualCompletion bool
	// StartTime is the initial virtual clock (default zero).
	StartTime time.Duration
}
