package pool

import "time"

// InstanceState is the lifecycle state of a managed instance.
type InstanceState string

const (
	// StateStarting means the instance is booting after a cold-start trigger
	// or warm-pool replenishment. It has a ReadyAt deadline.
	StateStarting InstanceState = "starting"
	// StateActive is ready and receives new requests via least-loaded routing.
	StateActive InstanceState = "active"
	// StateWarm is ready and idle in the warm pool; it can be borrowed.
	StateWarm InstanceState = "warm"
	// StateDraining is being gracefully removed: it receives no new routes,
	// keeps serving its in-flight requests, and may revert to Active when a
	// traffic spike needs the spare slots.
	StateDraining InstanceState = "draining"
)

// RequestState is the lifecycle state of a tracked request.
type RequestState string

const (
	// RequestQueued is waiting in the FIFO overflow queue because every
	// live slot is occupied and the instance cap is saturated.
	RequestQueued RequestState = "queued"
	// RequestStarting is bound to an in-flight cold-start instance and waits
	// for it to become ready (request coalescing).
	RequestStarting RequestState = "starting"
	// RequestRunning is dispatched to a ready instance and is in flight.
	RequestRunning RequestState = "running"
	// RequestCompleted has been reported complete by the runtime.
	RequestCompleted RequestState = "completed"
)

// Placement records how a request was placed by the router.
type Placement string

const (
	// PlacementActive was routed to a slot on an existing Active instance.
	PlacementActive Placement = "active"
	// PlacementWarmBorrow promoted a Warm instance to Active and used it.
	PlacementWarmBorrow Placement = "warm_borrow"
	// PlacementColdStart created a new cold-start instance for the request.
	PlacementColdStart Placement = "cold_start"
	// PlacementCoalesced was merged onto an in-flight cold-start instance's
	// remaining concurrency slot.
	PlacementCoalesced Placement = "coalesced"
	// PlacementDrainingReuse reverted a Draining instance to Active for a
	// traffic spike.
	PlacementDrainingReuse Placement = "draining_reuse"
	// PlacementQueued could not be placed immediately and entered the queue.
	PlacementQueued Placement = "queued"
)

// EventType identifies a controller lifecycle event.
type EventType string

const (
	EventInstanceReady       EventType = "instance_ready"
	EventWarmReady           EventType = "warm_ready"
	EventWarmCreated         EventType = "warm_created"
	EventDrainMarked         EventType = "drain_marked"
	EventInstanceReclaimed   EventType = "instance_reclaimed"
	EventDrainingReactivated EventType = "draining_reactivated"
)

// Assignment is the routing decision returned by Manager.Submit.
type Assignment struct {
	// RequestID is the caller-provided request id.
	RequestID string
	// FunctionID identifies the function pool.
	FunctionID string
	// InstanceID is the instance bound to the request; empty when queued.
	InstanceID string
	// Placement describes the routing path taken.
	Placement Placement
	// State is the request state after submission.
	State RequestState
	// QueuePos is the 1-based position in the FIFO queue when State is
	// RequestQueued.
	QueuePos int
	// CreatedAt is the submission time according to the injected clock.
	CreatedAt time.Time
	// StartedAt is when the request began executing on a ready instance.
	StartedAt time.Time
	// ReadyAt is the readiness time of the bound cold-start instance.
	ReadyAt time.Time
}

// InstanceInfo is an immutable snapshot of one instance.
type InstanceInfo struct {
	ID         string
	FunctionID string
	State      InstanceState
	// Load is the number of unfinished requests bound to the instance
	// (including requests waiting for a cold start).
	Load      int
	Capacity  int
	CreatedAt time.Time
	ReadyAt   time.Time
	DrainAt   time.Time
}

// RequestInfo is an immutable snapshot of one request.
type RequestInfo struct {
	ID          string
	FunctionID  string
	InstanceID  string
	State       RequestState
	Placement   Placement
	CreatedAt   time.Time
	StartedAt   time.Time
	ReadyAt     time.Time
	CompletedAt time.Time
}

// Event is a timestamped controller lifecycle notification.
type Event struct {
	Type       EventType
	FunctionID string
	InstanceID string
	At         time.Time
}

// Stats are cumulative counters and observed maxima for one function pool.
type Stats struct {
	// InstancesCreated counts every instance ever allocated (including the
	// initial resident and warm seeds).
	InstancesCreated int
	// InstancesReclaimed counts instances removed after graceful drain.
	InstancesReclaimed int
	// ColdStarts counts request-triggered cold-start instance creations.
	ColdStarts int
	// WarmCreated counts warm-pool replenishment cold starts.
	WarmCreated int
	// WarmBorrows counts requests that borrowed a warm instance.
	WarmBorrows int
	// CoalescedRequests counts requests merged onto in-flight cold starts.
	CoalescedRequests int
	// DrainingReused counts Draining instances safely reverted to Active.
	DrainingReused int
	// DrainMarked counts instances transitioned to Draining.
	DrainMarked int
	// RequestsSubmitted counts accepted requests.
	RequestsSubmitted int
	// RequestsCompleted counts reported completions.
	RequestsCompleted int
	// QueueMaxLength is the largest observed FIFO queue length.
	QueueMaxLength int
	// PeakConcurrency is the peak gauge retained in the sliding window at
	// the last snapshot/tick evaluation.
	PeakConcurrency int
	// ScaleDownWaves counts scale-down evaluation waves that marked at least
	// one instance Draining.
	ScaleDownWaves int
}

// Snapshot is a consistent point-in-time view of one function pool.
type Snapshot struct {
	Config      Config
	Now         time.Time
	Instances   []InstanceInfo
	Requests    []RequestInfo
	QueueLength int
	// PeakWindow is the peak total concurrency inside Config.PeakWindow.
	PeakWindow int
	Stats      Stats
}
