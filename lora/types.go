// Core domain types for the Multi-LoRA slot manager and batch scheduler.
// Timing is expressed in integer virtual ticks (Tick) so simulation is
// deterministic and free of wall-clock dependence.
package lora

// Tick is the deterministic virtual clock unit. One tick may represent a
// fixed wall-clock quantum (for example one millisecond); the engine itself
// never reads the wall clock.
type Tick int64

// SLO is the service-level urgency class attached to a request. Higher
// values receive stronger priority boosts while a request waits.
type SLO int

const (
	// SLOBestEffort is the lowest urgency class.
	SLOBestEffort SLO = 1
	// SLOStandard is the default urgency class.
	SLOStandard SLO = 2
	// SLOCritical is the highest urgency class and gets the largest boost.
	SLOCritical SLO = 3
)

// AdapterState is the explicit VRAM residency state machine for one adapter:
//
//	Unloaded -> Loading -> Ready -> Evicting -> Unloaded
//
// Evicting is entered only for a Ready slot whose request reference count is
// zero; the transition back to Unloaded completes the slot recycle.
type AdapterState int

const (
	// AdapterUnloaded means the adapter is not resident in a VRAM slot.
	AdapterUnloaded AdapterState = iota
	// AdapterLoading means weights are streaming into a VRAM slot over PCIe.
	AdapterLoading
	// AdapterReady means the adapter is resident and may join a batch.
	AdapterReady
	// AdapterEvicting means the slot is being recycled (refcount must be 0).
	AdapterEvicting
)

// String returns the stable machine-readable name of the state.
func (s AdapterState) String() string {
	switch s {
	case AdapterUnloaded:
		return "Unloaded"
	case AdapterLoading:
		return "Loading"
	case AdapterReady:
		return "Ready"
	case AdapterEvicting:
		return "Evicting"
	default:
		return "Unknown"
	}
}

// RequestState is the lifecycle state of an inference request.
type RequestState int

const (
	// RequestQueued waits in the scheduler queue for adapter admission.
	RequestQueued RequestState = iota
	// RequestRunning belongs to a dispatched batch that has not finished.
	RequestRunning
	// RequestCompleted finished its batch successfully.
	RequestCompleted
	// RequestTimedOut exceeded its deadline while still queued.
	RequestTimedOut
)

// String returns the stable name of the request state.
func (s RequestState) String() string {
	switch s {
	case RequestQueued:
		return "Queued"
	case RequestRunning:
		return "Running"
	case RequestCompleted:
		return "Completed"
	case RequestTimedOut:
		return "TimedOut"
	default:
		return "Unknown"
	}
}

// AdapterID uniquely identifies a LoRA adapter on the node.
type AdapterID string

// AdapterSpec is the static registration metadata for a LoRA adapter. Rank
// and weight size drive the simulated PCIe/host load latency; the request
// rank must match the registered rank.
type AdapterSpec struct {
	ID          AdapterID
	Rank        int
	WeightBytes int64

	// LoadTicksOverride fixes the host-memory -> VRAM transfer duration in
	// ticks. When zero it is derived from WeightBytes and the configured
	// PCIe bandwidth.
	LoadTicksOverride Tick
	// FetchTicksOverride fixes the storage/remote -> CPU-host-cache fetch
	// duration in ticks. When zero it is derived from WeightBytes and the
	// configured storage bandwidth. It is only paid on a cold host miss.
	FetchTicksOverride Tick
}

// Request is one inference request carrying its target adapter, rank
// specification and absolute timeout deadline.
//
// The runtime fields (State, AdmitTick, CompleteTick, BatchID, Late) are
// populated by the Scheduler and are safe to read after driving the engine.
type Request struct {
	ID       string
	Adapter  AdapterID
	Rank     int
	SLO      SLO
	Arrival  Tick
	Deadline Tick // absolute virtual tick; zero means no deadline

	// Runtime fields maintained by the scheduler.
	State        RequestState
	AdmitTick    Tick
	CompleteTick Tick
	BatchID      string
	Late         bool
}

// NewRequest builds a request with a relative timeout. A non-positive
// timeoutTicks means the request has no deadline.
func NewRequest(id string, adapter AdapterID, rank int, slo SLO, arrival Tick, timeoutTicks Tick) *Request {
	req := &Request{
		ID:      id,
		Adapter: adapter,
		Rank:    rank,
		SLO:     slo,
		Arrival: arrival,
	}
	if slo == 0 {
		req.SLO = SLOStandard
	}
	if timeoutTicks > 0 {
		req.Deadline = arrival + timeoutTicks
	}
	return req
}

// Transition records one explicit adapter state transition.
type Transition struct {
	Tick   Tick
	From   AdapterState
	To     AdapterState
	Reason string
}

// EventType enumerates the deterministic trace event kinds.
type EventType string

const (
	EvAdapterRegistered EventType = "adapter_registered"
	EvRequestArrived    EventType = "request_arrived"
	EvRequestTimeout    EventType = "request_timeout"
	EvBatchPlanned      EventType = "batch_planned"
	EvBatchCompleted    EventType = "batch_completed"
	EvLoadStarted       EventType = "load_started"
	EvLoadCompleted     EventType = "load_completed"
	EvLoadBlocked       EventType = "load_blocked"
	EvEvictStarted      EventType = "evict_started"
	EvEvictCompleted    EventType = "evict_completed"
	EvHostCacheEvicted  EventType = "host_cache_evicted"
)

// Block reason codes used by EvLoadBlocked events and Plan.Blocked.
const (
	ReasonAllVRAMSlicesPinned = "all_vram_slots_pinned"
	ReasonNoEvictableSlot     = "no_evictable_vram_slot"
	ReasonHostCachePinned     = "host_cache_slots_pinned"
	ReasonDeadlineExceeded    = "deadline_exceeded"
)

// Event is one ordered, deterministic trace record. Every scheduler state
// change relevant to slot management and scheduling is emitted as an event.
type Event struct {
	Tick      Tick
	Type      EventType
	Adapter   AdapterID
	RequestID string
	BatchID   string
	Slot      int
	// RefCount is the adapter request reference count observed at the
	// decision point (populated for eviction events).
	RefCount int
	From     AdapterState
	To       AdapterState
	// Ticks carries a duration/latency in ticks for load events.
	Ticks int64
	// Reason carries a stable machine-readable reason code.
	Reason string
	// Detail is a human-readable, deterministic summary.
	Detail string
}

// SlotInfo is an immutable point-in-time view of one VRAM slot.
type SlotInfo struct {
	Index    int
	Adapter  AdapterID
	State    AdapterState
	RefCount int
	LastUsed Tick
	LoadEnd  Tick
}

// HostSlotInfo is an immutable point-in-time view of one CPU host cache slot.
type HostSlotInfo struct {
	Index    int
	Adapter  AdapterID
	Pins     int
	LastUsed Tick
}

// Snapshot is a point-in-time view of the whole node.
type Snapshot struct {
	Tick          Tick
	VRAM          []SlotInfo
	Host          []HostSlotInfo
	Queued        int
	Running       int
	ReadyAdapters []AdapterID
}
