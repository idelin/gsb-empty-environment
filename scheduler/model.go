// Package scheduler provides a deterministic, critical-path-first DAG
// scheduling kernel for workflows constrained by CPU, memory and GPU quotas.
package scheduler

import (
	"context"
	"errors"
	"time"
)

var (
	// ErrInvalidDAG indicates that a DAG definition is malformed.
	ErrInvalidDAG = errors.New("scheduler: invalid DAG")
	// ErrCycle indicates that topological validation found a dependency cycle.
	ErrCycle = errors.New("scheduler: DAG contains a cycle")
	// ErrDuplicateNode indicates that a node ID is declared more than once.
	ErrDuplicateNode = errors.New("scheduler: duplicate node")
	// ErrUnknownNode indicates that an edge references a missing node.
	ErrUnknownNode = errors.New("scheduler: unknown node")
	// ErrInvalidConfig indicates that scheduler configuration is invalid.
	ErrInvalidConfig = errors.New("scheduler: invalid configuration")
)

// Resources is a multidimensional resource vector. Units are chosen by the
// caller: CPU cores/millicores, memory MiB/GiB and GPU devices can all be
// represented consistently.
type Resources struct {
	CPU    int64
	Memory int64
	GPU    int64
}

// Add returns the component-wise sum.
func (r Resources) Add(other Resources) Resources {
	return Resources{CPU: r.CPU + other.CPU, Memory: r.Memory + other.Memory, GPU: r.GPU + other.GPU}
}

// Sub returns the component-wise difference.
func (r Resources) Sub(other Resources) Resources {
	return Resources{CPU: r.CPU - other.CPU, Memory: r.Memory - other.Memory, GPU: r.GPU - other.GPU}
}

// Fits reports whether r is within limit in every dimension.
func (r Resources) Fits(limit Resources) bool {
	return r.CPU <= limit.CPU && r.Memory <= limit.Memory && r.GPU <= limit.GPU
}

// NonNegative reports whether every resource dimension is non-negative.
func (r Resources) NonNegative() bool {
	return r.CPU >= 0 && r.Memory >= 0 && r.GPU >= 0
}

// IsZero reports whether all dimensions are zero.
func (r Resources) IsZero() bool {
	return r.CPU == 0 && r.Memory == 0 && r.GPU == 0
}

// Node is one schedulable DAG vertex. Duration is the declared execution time
// used by CPM and the deterministic event timeline.
type Node struct {
	ID           string
	Duration     time.Duration
	Requirements Resources
}

// Edge is a directed dependency From -> To. To becomes ready only after From
// succeeds unless failure propagation marks it skipped.
type Edge struct {
	From string
	To   string
}

// DAG is the complete workflow graph.
type DAG struct {
	Nodes []Node
	Edges []Edge
}

// Status is the lifecycle state of a node.
type Status string

const (
	StatusPending   Status = "PENDING"
	StatusReady     Status = "READY"
	StatusRunning   Status = "RUNNING"
	StatusSucceeded Status = "SUCCEEDED"
	StatusFailed    Status = "FAILED"
	StatusSkipped   Status = "SKIPPED"
)

// Policy controls how a failure affects nodes outside the failed node's
// transitive downstream closure.
type Policy string

const (
	// PolicyFailFast stops admitting new work and skips every unstarted node.
	PolicyFailFast Policy = "fail-fast"
	// PolicyContinueOnUnrelated skips only the failed node's unreachable
	// downstream closure and continues unrelated branches.
	PolicyContinueOnUnrelated Policy = "continue-on-unrelated"
)

// RunStatus is the terminal outcome of a scheduling run.
type RunStatus string

const (
	RunCompleted RunStatus = "COMPLETED"
	RunFailed    RunStatus = "FAILED"
	RunCanceled  RunStatus = "CANCELED"
)

// Config configures a Scheduler.
type Config struct {
	Capacity            Resources
	Policy              Policy
	StarvationThreshold time.Duration
	Failure             func(node Node) error
	DispatchHook        func(record DispatchRecord)
}

// DispatchRecord is an immutable audit entry for one dispatch decision.
type DispatchRecord struct {
	Sequence   int
	Round      int
	Time       time.Duration
	NodeID     string
	Slack      time.Duration
	Wait       time.Duration
	Allocation Resources
}

// Reservation describes a future resource slot guarded for a blocked,
// high-priority ready node.
type Reservation struct {
	NodeID        string
	Requirements  Resources
	CreatedAt     time.Duration
	EarliestStart time.Duration
	Wait          time.Duration
	Starved       bool
}

// ResourceAccount tracks acquired and released allocations.
type ResourceAccount struct {
	Acquired Resources
	Released Resources
	Current  Resources
}

// LedgerEntry records one resource acquisition or release.
type LedgerEntry struct {
	Time     time.Duration
	NodeID   string
	Kind     string
	Resource Resources
	Balance  Resources
}

// NodeReport is the final state and CPM timing of one node.
type NodeReport struct {
	ID             string
	Status         Status
	Slack          time.Duration
	EarliestStart  time.Duration
	EarliestFinish time.Duration
	LatestStart    time.Duration
	LatestFinish   time.Duration
	ReadyAt        time.Duration
	Start          time.Duration
	End            time.Duration
	Wait           time.Duration
	Attempts       int
	Allocation     Resources
	Reason         string
}

// Report contains the deterministic schedule and audit information.
type Report struct {
	Status        RunStatus
	Makespan      time.Duration
	Rounds        int
	CriticalPath  []string
	DispatchOrder []string
	Dispatches    []DispatchRecord
	Nodes         map[string]NodeReport
	Reservations  []Reservation
	PeakUsage     Resources
	Account       ResourceAccount
	Ledger        []LedgerEntry
	FailedNodes   []string
	SkippedNodes  []string
}

// Schedule validates the DAG and runs one deterministic scheduling pass.
func Schedule(ctx context.Context, dag DAG, cfg Config) (*Report, error) {
	scheduler, err := New(dag, cfg)
	if err != nil {
		return nil, err
	}
	return scheduler.Run(ctx)
}
