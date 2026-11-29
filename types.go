package ownership

import (
	"fmt"
	"sort"
)

// ObjectID uniquely identifies an object in the simulated cluster.
type ObjectID string

// ObjectRef is the Ray-style name for an object handle.
type ObjectRef = ObjectID

// NodeID uniquely identifies a node in the simulated cluster.
type NodeID string

// TaskID uniquely identifies a task.
type TaskID string

// RefKind enumerates the five distributed reference classes tracked by an
// object's owner.
type RefKind uint8

const (
	// RefLocal is a reference held by a process on the owner node.
	RefLocal RefKind = iota + 1
	// RefSubmitted is a reference held by an in-flight submitted task.
	RefSubmitted
	// RefBorrowed is a reference held by a remote borrower.
	RefBorrowed
	// RefNested is a reference embedded in another owned object.
	RefNested
	// RefLineage is a reference retained so a dependent object can be rebuilt.
	RefLineage
)

func (k RefKind) String() string {
	switch k {
	case RefLocal:
		return "local"
	case RefSubmitted:
		return "submitted"
	case RefBorrowed:
		return "borrowed"
	case RefNested:
		return "nested"
	case RefLineage:
		return "lineage"
	default:
		return fmt.Sprintf("ref(%d)", uint8(k))
	}
}

// RefCounts is the owner-side view of all references to one object.
type RefCounts struct {
	Local     int
	Submitted int
	Borrowed  int
	Nested    int
	Lineage   int
}

// Total returns the number of references of every kind.
func (r RefCounts) Total() int {
	return r.Local + r.Submitted + r.Borrowed + r.Nested + r.Lineage
}

// Get returns the count for a single reference kind.
func (r RefCounts) Get(kind RefKind) int {
	switch kind {
	case RefLocal:
		return r.Local
	case RefSubmitted:
		return r.Submitted
	case RefBorrowed:
		return r.Borrowed
	case RefNested:
		return r.Nested
	case RefLineage:
		return r.Lineage
	default:
		return 0
	}
}

func (r *RefCounts) add(kind RefKind, delta int) {
	switch kind {
	case RefLocal:
		r.Local += delta
	case RefSubmitted:
		r.Submitted += delta
	case RefBorrowed:
		r.Borrowed += delta
	case RefNested:
		r.Nested += delta
	case RefLineage:
		r.Lineage += delta
	}
}

// TaskSpec is the immutable description of a task. It is retained as lineage
// while at least one of its outputs is alive.
type TaskSpec struct {
	ID            TaskID
	Owner         NodeID
	Name          string
	Inputs        []ObjectID
	Outputs       []ObjectID
	OutputSizes   map[ObjectID]int64
	Deterministic bool
	// MaxRetries is the maximum number of lineage-reconstruction executions.
	// A negative value means unlimited and zero means no replay is allowed.
	MaxRetries int
	// LineageBytes is the accounting cost of retaining this task spec. Zero
	// uses a deterministic estimate.
	LineageBytes int64
}

// TaskState is the lifecycle state of a simulated task.
type TaskState string

const (
	TaskSubmitted TaskState = "submitted"
	TaskFinished  TaskState = "finished"
	TaskFailed    TaskState = "failed"
)

// TaskInfo is a read-only snapshot of a task.
type TaskInfo struct {
	ID              TaskID
	Owner           NodeID
	Spec            TaskSpec
	State           TaskState
	Err             error
	Retries         int
	Attempts        int
	LineageRetained bool
	LineageTrimmed  bool
}

// ObjectInfo is a read-only snapshot of an object's owner-side state and
// directory locations.
type ObjectInfo struct {
	ID             ObjectID
	Owner          NodeID
	Size           int64
	Refs           RefCounts
	Alive          bool
	Collected      bool
	Lost           bool
	OwnerDied      bool
	Pending        bool
	Spilled        bool
	LineageTrimmed bool
	LineageError   error
	Recomputable   bool
	Locations      []NodeID
	Borrowers      []NodeID
	PendingError   error
}

// NodeInfo is a read-only snapshot of a node.
type NodeInfo struct {
	ID       NodeID
	Alive    bool
	Capacity int64
	Used     int64
	Replicas []ObjectID
}

// LocalRef is a token for one local reference. Release it with ReleaseLocal.
type LocalRef struct {
	Object ObjectID
	Holder NodeID

	id     uint64
	active bool
}

// ContainedInOwned is one link in the nested-object borrow chain. A borrowed
// ref X becomes ContainedInOwned when a borrower embeds it in an object it
// owns; the Next field links to the containment of that carrier.
type ContainedInOwned struct {
	Object       ObjectID
	Carrier      ObjectID
	CarrierOwner NodeID
	Depth        int
	Next         *ContainedInOwned
}

// BorrowToken tracks a remote borrowed reference. It is returned with
// ReturnBorrow, forwarded with ForwardBorrow, or converted to a nested ref with
// NestBorrow.
type BorrowToken struct {
	Object      ObjectID
	Owner       NodeID
	Borrower    NodeID
	ContainedIn *ContainedInOwned

	id     uint64
	active bool
	nested bool
}

// ReconstructionPlan is the minimal topological task set needed to rebuild a
// lost object. Tasks are ordered producers-first.
type ReconstructionPlan struct {
	Root    ObjectID
	Tasks   []PlannedTask
	Skipped []ObjectID
	Target  NodeID
}

// PlannedTask is one task in a reconstruction plan.
type PlannedTask struct {
	TaskID  TaskID
	Spec    TaskSpec
	Retries int
}

// ScheduledTask records one simulated reconstruction execution.
type ScheduledTask struct {
	Order   int
	TaskID  TaskID
	Node    NodeID
	Retries int
	Outputs []ObjectID
}

// ExecutionResult records a completed reconstruction plan.
type ExecutionResult struct {
	Root      ObjectID
	Scheduled []ScheduledTask
	Recovered []ObjectID
}

// FailureReport is returned by FailNode. It records replica loss, owner death,
// task failures, and any reconstruction plans produced for recoverable objects.
type FailureReport struct {
	Node             NodeID
	LostObjects      []ObjectID
	OwnerLostObjects []ObjectID
	FailedTasks      []TaskID
	Collected        []ObjectID
	Plans            map[ObjectID]*ReconstructionPlan
	PlanErrors       map[ObjectID]error
}

func uniqueSortedTaskIDs(ids []TaskID) []TaskID {
	if len(ids) == 0 {
		return nil
	}
	seen := make(map[TaskID]struct{}, len(ids))
	out := make([]TaskID, 0, len(ids))
	for _, id := range ids {
		if _, ok := seen[id]; ok {
			continue
		}
		seen[id] = struct{}{}
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}
