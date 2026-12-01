// Package scheduler implements the master-side scheduling primitives of a
// batch engine: a stage/task DAG, shuffle output tracking, fetch-failure
// recovery and speculative execution.
//
// The package is deliberately self contained. A Scheduler never talks to an
// executor directly. Instead callers start it, feed it executor reports and
// consume the returned Actions (launch, kill, job finished / aborted).
package scheduler

import (
	"errors"
	"fmt"
	"time"
)

// StageID identifies a stage in a JobSpec.
type StageID int

// PartitionID identifies one output partition of a stage.
type PartitionID int

// TaskID identifies the task that produces one partition of a stage.
type TaskID struct {
	Stage     StageID
	Partition PartitionID
}

func (t TaskID) String() string {
	return fmt.Sprintf("stage-%d/partition-%d", t.Stage, t.Partition)
}

// AttemptID is a scheduler-wide unique attempt identifier.
type AttemptID uint64

// AttemptEpoch is the retry generation of a stage. Every attempt remembers the
// epoch in which it was created. Reports carrying an older epoch are stale and
// can never commit output.
type AttemptEpoch uint64

// JobState is the lifecycle state of a job.
type JobState int

const (
	JobPending JobState = iota
	JobRunning
	JobSucceeded
	JobAborted
)

func (s JobState) String() string {
	switch s {
	case JobPending:
		return "pending"
	case JobRunning:
		return "running"
	case JobSucceeded:
		return "succeeded"
	case JobAborted:
		return "aborted"
	default:
		return fmt.Sprintf("JobState(%d)", int(s))
	}
}

// AttemptState is the lifecycle state of one TaskAttempt.
type AttemptState int

const (
	AttemptPending AttemptState = iota
	AttemptRunning
	AttemptSucceeded
	AttemptFailed
	AttemptKilled
)

func (s AttemptState) String() string {
	switch s {
	case AttemptPending:
		return "pending"
	case AttemptRunning:
		return "running"
	case AttemptSucceeded:
		return "succeeded"
	case AttemptFailed:
		return "failed"
	case AttemptKilled:
		return "killed"
	default:
		return fmt.Sprintf("AttemptState(%d)", int(s))
	}
}

// Terminal reports whether no further state transition is possible.
func (s AttemptState) Terminal() bool {
	return s == AttemptSucceeded || s == AttemptFailed || s == AttemptKilled
}

// TaskAttempt is an immutable snapshot of an attempt. The scheduler keeps its
// own copy; callers may retain returned snapshots without locking.
type TaskAttempt struct {
	ID          AttemptID
	Task        TaskID
	Epoch       AttemptEpoch
	Executor    string
	State       AttemptState
	Progress    float64
	Speculative bool
	CreatedAt   time.Time
	StartedAt   time.Time
	FinishedAt  time.Time
	Reason      string
}

// OutputLocation describes one committed shuffle output partition.
type OutputLocation struct {
	Executor string
	Address  string
	Size     int64
}

// MapOutput is the location table entry for one map partition.
type MapOutput struct {
	Stage     StageID
	Partition PartitionID
	Attempt   AttemptID
	Epoch     AttemptEpoch
	Executor  string
	Address   string
	Size      int64
}

// StageSpec declares a stage and its shuffle parents. A stage is runnable only
// after every partition of every parent has a valid output location.
type StageSpec struct {
	ID         StageID
	Name       string
	Partitions int
	Parents    []StageID
	// MaxFailures overrides Options.MaxStageFailures when positive.
	MaxFailures int
}

// JobSpec is a complete DAG of stages.
type JobSpec struct {
	Name   string
	Stages []StageSpec
}

// Job and Stage are aliases that make simple declarations read naturally.
type Job = JobSpec
type Stage = StageSpec

// SpeculationOptions controls how long-tail tasks are detected.
type SpeculationOptions struct {
	// Disabled turns speculation off. The zero value leaves speculation on.
	Disabled bool

	// ProgressPercentile is the percentile used to identify the slow half of
	// the running tasks. Defaults to 0.5 (median).
	ProgressPercentile float64

	// SlowFactor is the minimum ratio between an attempt's estimated remaining
	// time and the median remaining time of its peers. Defaults to 2.
	SlowFactor float64

	// MinProgress and MaxProgress bound when an attempt may be speculated.
	// Defaults are 0.05 and 0.90.
	MinProgress float64
	MaxProgress float64

	// MinRunningTasks is the number of running attempts needed before a stage
	// is considered for speculation. Defaults to 2.
	MinRunningTasks int

	// MaxSpeculativeAttemptsPerTask caps duplicates for one task. Defaults to 1.
	MaxSpeculativeAttemptsPerTask int

	// Cooldown prevents repeated speculation for the same task. Zero disables
	// the cooldown.
	Cooldown time.Duration
}

// Options configures a Scheduler.
type Options struct {
	// MaxStageFailures is the number of stage recovery generations allowed
	// before the job is aborted. A stage is aborted when its failure count
	// exceeds this value. Values <= 0 use the default of 4.
	MaxStageFailures int

	// MaxTaskFailures is the number of failed non-speculative attempts for one
	// task in one epoch before the whole stage is retried. Values <= 0 use the
	// default of 4.
	MaxTaskFailures int

	Speculation SpeculationOptions
}

// DefaultOptions returns the defaults used by New for zero-valued fields.
func DefaultOptions() Options {
	return Options{
		MaxStageFailures: 4,
		MaxTaskFailures:  4,
		Speculation: SpeculationOptions{
			ProgressPercentile:            0.5,
			SlowFactor:                    2.0,
			MinProgress:                   0.05,
			MaxProgress:                   0.90,
			MinRunningTasks:               2,
			MaxSpeculativeAttemptsPerTask: 1,
		},
	}
}

func (o *Options) normalize() {
	if o.MaxStageFailures <= 0 {
		o.MaxStageFailures = 4
	}
	if o.MaxTaskFailures <= 0 {
		o.MaxTaskFailures = 4
	}

	s := &o.Speculation
	if s.ProgressPercentile <= 0 || s.ProgressPercentile > 1 {
		s.ProgressPercentile = 0.5
	}
	if s.SlowFactor <= 0 {
		s.SlowFactor = 2.0
	}
	if s.MinProgress == 0 {
		s.MinProgress = 0.05
	}
	if s.MaxProgress == 0 {
		s.MaxProgress = 0.90
	}
	if s.MinProgress < 0 {
		s.MinProgress = 0
	}
	if s.MaxProgress > 1 {
		s.MaxProgress = 1
	}
	if s.MinProgress > s.MaxProgress {
		s.MinProgress, s.MaxProgress = s.MaxProgress, s.MinProgress
	}
	if s.MinRunningTasks <= 0 {
		s.MinRunningTasks = 2
	}
	if s.MaxSpeculativeAttemptsPerTask <= 0 {
		s.MaxSpeculativeAttemptsPerTask = 1
	}
}

// ActionKind identifies an instruction emitted by the scheduler.
type ActionKind string

const (
	ActionLaunch       ActionKind = "launch"
	ActionKill         ActionKind = "kill"
	ActionJobSucceeded ActionKind = "job_succeeded"
	ActionJobAborted   ActionKind = "job_aborted"
)

// LaunchDirective asks the caller to place an attempt on an executor.
type LaunchDirective struct {
	Attempt     AttemptID
	Task        TaskID
	Epoch       AttemptEpoch
	Speculative bool
}

// KillDirective asks the caller to stop an attempt. Attempts killed by the
// scheduler are already terminal from the scheduler's point of view, so a
// subsequent report from them cannot commit output.
type KillDirective struct {
	Attempt  AttemptID
	Task     TaskID
	Epoch    AttemptEpoch
	Executor string
	Reason   string
}

// Action is one unit of work emitted for the caller.
type Action struct {
	Kind   ActionKind
	Launch *LaunchDirective
	Kill   *KillDirective
	Reason string
}

// FetchFailed reports that a reducer could not fetch one or more upstream map
// partitions. MissingPartitions is interpreted as the precise set of corrupt
// or lost partitions. If it is empty, Executor is used to derive all outputs
// of MapStage that currently live on the lost executor.
type FetchFailed struct {
	Reducer           AttemptID
	MapStage          StageID
	MissingPartitions []PartitionID
	Executor          string
	Cause             string
}

// TaskStatus is a read-only snapshot of a task.
type TaskStatus struct {
	Task                TaskID
	Epoch               AttemptEpoch
	Committed           bool
	CommittedAttempt    AttemptID
	Attempts            []AttemptID
	ActiveAttempts      []AttemptID
	FailedAttempts      int
	SpeculativeAttempts int
}

// StageStatus is a read-only snapshot of a stage.
type StageStatus struct {
	ID             StageID
	Name           string
	Epoch          AttemptEpoch
	Failures       int
	MaxFailures    int
	Done           bool
	Committed      int
	Partitions     int
	ActiveAttempts int
}

// Stats contains monotonic scheduler counters.
type Stats struct {
	Launches            int
	SpeculativeLaunches int
	Commits             int
	Kills               int
	LateReports         int
	DuplicateCommits    int
	FetchFailures       int
	StageRetries        int
	Aborts              int
}

// Errors returned by the scheduler. Reports that lose a race are rejected
// without mutating committed state; callers can use errors.Is to distinguish
// an expected stale report from a programming error.
var (
	ErrJobFinished          = errors.New("scheduler: job already finished")
	ErrUnknownAttempt       = errors.New("scheduler: unknown attempt")
	ErrUnknownStage         = errors.New("scheduler: unknown stage")
	ErrStaleAttempt         = errors.New("scheduler: stale attempt epoch")
	ErrAttemptTerminal      = errors.New("scheduler: attempt already terminal")
	ErrTaskAlreadyCommitted = errors.New("scheduler: task already committed")
	ErrNotDependency        = errors.New("scheduler: stage is not an upstream dependency")
	ErrMissingFetchInfo     = errors.New("scheduler: fetch failure needs partitions or an executor")
	ErrInvalidPartition     = errors.New("scheduler: invalid partition")
	ErrInvalidJob           = errors.New("scheduler: invalid job")
	ErrInvalidProgress      = errors.New("scheduler: invalid progress")
)
