package affinitysched

import "time"

// ShardRef is a data-locality hint for one task input shard.
type ShardRef struct {
	// ShardID uniquely identifies the shard.
	ShardID string
	// Size is the shard size in bytes.
	Size int64
	// Affinity lists the IDs of nodes that already cache the shard locally.
	Affinity []string
}

// Task is one vertex of the computation DAG.
type Task struct {
	// ID is the unique task identifier.
	ID string
	// Inputs are the external input shards with locality hints.
	Inputs []ShardRef
	// DependsOn lists the IDs of upstream tasks whose outputs this task reads.
	DependsOn []string
	// EstMemory is the peak resident memory of the task while running.
	EstMemory int64
	// OutputBytes is the retained intermediate output size after completion.
	// Zero denotes a leaf/sink task whose result is not retained.
	OutputBytes int64
	// RunDuration is the simulated execution time.
	RunDuration time.Duration
	// Capabilities are the node capabilities required to run the task.
	Capabilities []string
	// LockedNode hard-pins the task to one node. It is never stolen or
	// placed elsewhere. Empty means the task is free to move.
	LockedNode string
}

// Node is a worker with a local memory budget.
type Node struct {
	// ID is the unique node identifier.
	ID string
	// MemoryLimit is the hard resident-memory quota in bytes.
	MemoryLimit int64
	// HighWatermark is the fraction of MemoryLimit that triggers
	// backpressure, in (0,1]. Zero defaults to 0.8.
	HighWatermark float64
	// Capabilities are the capabilities offered by this node.
	Capabilities []string
}

// AffinityPolicy selects how soft affinity is enforced.
type AffinityPolicy int

const (
	// PolicyNearest schedules immediately on the cheapest eligible node,
	// only buffering on a zero-cost affinity node while its queue has room.
	PolicyNearest AffinityPolicy = iota
	// PolicyWait waits up to Config.AffinityWait for the preferred affinity
	// node before falling back to a remote eligible node.
	PolicyWait
)

// ReleasePolicy selects which consumer runs first while a node is under
// memory backpressure.
type ReleasePolicy int

const (
	// ReleaseDFS drives execution toward the deepest downstream consumer
	// (largest DAG depth, then smallest distance to a sink), releasing
	// retained intermediates as quickly as possible.
	ReleaseDFS ReleasePolicy = iota
	// ReleaseFIFO services consumers in the order they became ready.
	ReleaseFIFO
)

// EventKind enumerates scheduler observations.
type EventKind int

const (
	// EventTaskStarted is emitted when a task begins running on a node.
	EventTaskStarted EventKind = iota
	// EventTaskFinished is emitted when a task completes.
	EventTaskFinished
	// EventRemoteRead is emitted per shard/output fetched over the network
	// or from spilled storage because it is not local to the running node.
	EventRemoteRead
	// EventBackpressure is emitted on a scheduling pass when a node is at
	// its high watermark and new parent dispatch is suspended.
	EventBackpressure
	// EventSteal is emitted when an idle node steals a queued task.
	EventSteal
	// EventSpill is emitted when a retained output is spilled to release
	// memory as a last-resort liveness measure.
	EventSpill
	// EventSoftWait is emitted when a task defers remote execution to wait
	// for its affinity node.
	EventSoftWait
)

// Event is one scheduler observation.
type Event struct {
	Kind     EventKind
	Time     time.Duration
	TaskID   string
	NodeID   string
	FromNode string
	Bytes    int64
	Detail   string
}

// EventHandler receives scheduling events, in deterministic order.
type EventHandler func(Event)

// Config parameterizes a Scheduler.
type Config struct {
	// Policy selects the soft-affinity strategy. Defaults to PolicyNearest.
	Policy AffinityPolicy
	// AffinityWait is the maximum deferral window for PolicyWait.
	AffinityWait time.Duration
	// Release selects the backpressure consumer order. Defaults to
	// ReleaseDFS.
	Release ReleasePolicy
	// MaxQueuePerNode is the per-node affinity dispatch buffer length.
	// Zero defaults to 8. Tasks buffered here are stealable overflow.
	MaxQueuePerNode int
	// EnableStealing turns on cross-node work stealing.
	EnableStealing bool
	// StealQueueThreshold is the minimum victim queue length to steal from.
	// Zero defaults to 4.
	StealQueueThreshold int
	// StealLoadGap is the minimum victim-vs-thief queue length difference.
	// Zero defaults to 2.
	StealLoadGap int
	// MaxRounds caps scheduling iterations as a safety guard. Zero
	// defaults to 1,000,000.
	MaxRounds int
	// OnEvent, when non-nil, receives every scheduling event.
	OnEvent EventHandler
}

// Stats summarizes a scheduler run.
type Stats struct {
	// TasksCompleted is the number of tasks that reached completion.
	TasksCompleted int
	// TasksSpilled is the number of retained outputs evicted to storage.
	TasksSpilled int
	// Steals is the number of cross-node task steals.
	Steals int
	// RemoteReads is the number of non-local input fetches.
	RemoteReads int
	// RemoteBytes is the total bytes fetched remotely or from spill.
	RemoteBytes int64
	// SoftWaits counts tasks that deferred execution for affinity.
	SoftWaits int
	// BackpressureEvents counts passes where a node was above high water.
	BackpressureEvents int
	// MaxResident is the peak resident memory observed per node.
	MaxResident map[string]int64
	// NodeTaskStarts is the number of task starts per node.
	NodeTaskStarts map[string]int
	// Makespan is the simulated total execution time.
	Makespan time.Duration
}

// DefaultConfig returns a configuration with stealing and DFS release enabled.
func DefaultConfig() Config {
	return Config{
		Policy:              PolicyNearest,
		Release:             ReleaseDFS,
		MaxQueuePerNode:     8,
		EnableStealing:      true,
		StealQueueThreshold: 4,
		StealLoadGap:        2,
		MaxRounds:           1_000_000,
	}
}
