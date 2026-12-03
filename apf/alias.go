// Package apf is the conventional import-path facade for the APF package
// implemented at the module root (package apf, import path
// "prescreen.local/ps-6ab5742fca"). Every exported identifier is re-exported
// through a type alias or value alias, so
//
//	import apf "prescreen.local/ps-6ab5742fca/apf"
//
// is fully equivalent to importing the module root.
package apf

import rootapf "prescreen.local/ps-6ab5742fca"

// Types.
type (
	SubjectKind                = rootapf.SubjectKind
	DistinguisherType          = rootapf.DistinguisherType
	RequestState               = rootapf.RequestState
	RejectReason               = rootapf.RejectReason
	EventKind                  = rootapf.EventKind
	Subject                    = rootapf.Subject
	ResourceRule               = rootapf.ResourceRule
	NonResourceRule            = rootapf.NonResourceRule
	PolicyRule                 = rootapf.PolicyRule
	FlowDistinguisherMethod    = rootapf.FlowDistinguisherMethod
	FlowSchema                 = rootapf.FlowSchema
	QueuingConfig              = rootapf.QueuingConfig
	PriorityLevelConfig        = rootapf.PriorityLevelConfig
	PriorityLevelConfiguration = rootapf.PriorityLevelConfiguration
	QueuingConfiguration       = rootapf.QueuingConfiguration
	Request                    = rootapf.Request
	Classification             = rootapf.Classification
	Event                      = rootapf.Event
	HandleInfo                 = rootapf.HandleInfo
	QueueInfo                  = rootapf.QueueInfo
	LevelInfo                  = rootapf.LevelInfo
	Stats                      = rootapf.Stats
	Snapshot                   = rootapf.Snapshot
	Config                     = rootapf.Config
	AdmissionError             = rootapf.AdmissionError
	Classifier                 = rootapf.Classifier
	ShardSelector              = rootapf.ShardSelector
	Handle                     = rootapf.Handle
	Scheduler                  = rootapf.Scheduler
)

// Subject kinds.
const (
	SubjectUser           = rootapf.SubjectUser
	SubjectGroup          = rootapf.SubjectGroup
	SubjectServiceAccount = rootapf.SubjectServiceAccount
)

// Flow distinguisher types.
const (
	DistinguisherByUser      = rootapf.DistinguisherByUser
	DistinguisherByNamespace = rootapf.DistinguisherByNamespace
	DistinguisherNone        = rootapf.DistinguisherNone
)

// Request states.
const (
	StateWaiting   = rootapf.StateWaiting
	StateRunning   = rootapf.StateRunning
	StateCompleted = rootapf.StateCompleted
	StateEvicted   = rootapf.StateEvicted
	StatePreempted = rootapf.StatePreempted
	StateRejected  = rootapf.StateRejected
)

// Rejection reasons.
const (
	ReasonNoFlowSchema  = rootapf.ReasonNoFlowSchema
	ReasonQueueFull     = rootapf.ReasonQueueFull
	ReasonInvalidConfig = rootapf.ReasonInvalidConfig
	ReasonTimeout       = rootapf.ReasonTimeout
	ReasonPreempted     = rootapf.ReasonPreempted
	ReasonSeatOversize  = rootapf.ReasonSeatOversize
)

// Event kinds.
const (
	EventAdmitted   = rootapf.EventAdmitted
	EventDispatched = rootapf.EventDispatched
	EventCompleted  = rootapf.EventCompleted
	EventEvicted    = rootapf.EventEvicted
	EventPreempted  = rootapf.EventPreempted
	EventRequeued   = rootapf.EventRequeued
	EventRejected   = rootapf.EventRejected
	EventBorrowed   = rootapf.EventBorrowed
	EventReclaimed  = rootapf.EventReclaimed
)

// Sentinel errors (same underlying values as the root package, so errors.Is
// works across both import paths).
var (
	ErrNoFlowSchema             = rootapf.ErrNoFlowSchema
	ErrQueueFull                = rootapf.ErrQueueFull
	ErrInvalidConfig            = rootapf.ErrInvalidConfig
	ErrNotFound                 = rootapf.ErrNotFound
	ErrSeatWidthExceedsCapacity = rootapf.ErrSeatWidthExceedsCapacity
)

// NewClassifier builds a sorted FlowSchema classifier.
func NewClassifier(schemas []FlowSchema) *Classifier {
	return rootapf.NewClassifier(schemas)
}

// Distinguisher computes the flow key for a schema and request.
func Distinguisher(fs *FlowSchema, req Request) string {
	return rootapf.Distinguisher(fs, req)
}

// NewShardSelector constructs a deterministic shuffle-shard selector.
func NewShardSelector(queues, handSize int, seed uint64) (*ShardSelector, error) {
	return rootapf.NewShardSelector(queues, handSize, seed)
}

// SelectLightest picks the hand shard with the smallest backlog.
func SelectLightest(hand []int, backlog []int) int {
	return rootapf.SelectLightest(hand, backlog)
}

// NewScheduler validates configuration and builds the APF scheduler.
func NewScheduler(cfg Config) (*Scheduler, error) {
	return rootapf.NewScheduler(cfg)
}

// NominalSeatsFromShares resolves nominal seats from concurrency shares.
func NominalSeatsFromShares(shares, totalShares, serverConcurrency int) int {
	return rootapf.NominalSeatsFromShares(shares, totalShares, serverConcurrency)
}
