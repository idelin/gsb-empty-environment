package ownership

import (
	"errors"
	"fmt"
)

// ErrorKind classifies failures that can be observed by tasks and ref holders.
type ErrorKind string

const (
	ErrorKindOwnerDied  ErrorKind = "owner_died"
	ErrorKindObjectLost ErrorKind = "object_lost"
)

var (
	// ErrObjectNotFound is returned when an object id is unknown.
	ErrObjectNotFound = errors.New("ownership: object not found")
	// ErrObjectCollected is returned when an object has already been collected.
	ErrObjectCollected = errors.New("ownership: object already collected")
	// ErrObjectLost is the sentinel matched by ObjectLostError.
	ErrObjectLost = errors.New("ownership: object lost")
	// ErrOwnerDied is the sentinel matched by OwnerDiedError.
	ErrOwnerDied = errors.New("ownership: object owner died")

	// ErrNodeNotFound is returned for an unknown node.
	ErrNodeNotFound = errors.New("ownership: node not found")
	// ErrNodeDead is returned when operating on a failed node.
	ErrNodeDead = errors.New("ownership: node is dead")
	// ErrNodeExists is returned when adding a duplicate node.
	ErrNodeExists = errors.New("ownership: node already exists")

	// ErrDuplicateObject is returned when creating an object id twice.
	ErrDuplicateObject = errors.New("ownership: object already exists")
	// ErrDuplicateTask is returned when submitting a task id twice.
	ErrDuplicateTask = errors.New("ownership: task already exists")
	// ErrTaskNotFound is returned for an unknown task.
	ErrTaskNotFound = errors.New("ownership: task not found")
	// ErrTaskFinished is returned when mutating a finished task.
	ErrTaskFinished = errors.New("ownership: task already finished")

	// ErrDoubleRelease is returned when a ref token is released twice.
	ErrDoubleRelease = errors.New("ownership: reference already released")
	// ErrNestedBorrow is returned when returning a borrow that became a nested ref.
	ErrNestedBorrow = errors.New("ownership: borrow is contained by an owned object")
	// ErrNotCarrierOwner is returned when a borrower nests a ref into an object it
	// does not own.
	ErrNotCarrierOwner = errors.New("ownership: borrower does not own carrier object")
	// ErrContainmentCycle is returned for cyclic nested-object containment.
	ErrContainmentCycle = errors.New("ownership: cyclic nested-object containment")

	// ErrReconstructionNotNeeded is returned when an object still has a live replica.
	ErrReconstructionNotNeeded = errors.New("ownership: object still has a live replica")
	// ErrNoLineage is returned when reconstruction has no retained task lineage.
	ErrNoLineage = errors.New("ownership: no retained lineage")
	// ErrInvalidArgument is returned for malformed API input.
	ErrInvalidArgument = errors.New("ownership: invalid argument")
)

// OwnerDiedError means the owner of an object (or of a task) failed before the
// object became usable. It is fatal: lineage reconstruction cannot recover it.
type OwnerDiedError struct {
	Object ObjectID
	Owner  NodeID
	Task   TaskID
	Detail string
}

func (e *OwnerDiedError) Error() string {
	switch {
	case e.Object != "" && e.Task != "":
		return fmt.Sprintf("ownership: owner %s of object %s died while task %s was pending: %s",
			e.Owner, e.Object, e.Task, e.Detail)
	case e.Object != "":
		return fmt.Sprintf("ownership: owner %s of object %s died: %s", e.Owner, e.Object, e.Detail)
	case e.Task != "":
		return fmt.Sprintf("ownership: owner %s of task %s died: %s", e.Owner, e.Task, e.Detail)
	default:
		return fmt.Sprintf("ownership: owner node %s died: %s", e.Owner, e.Detail)
	}
}

func (e *OwnerDiedError) Kind() ErrorKind { return ErrorKindOwnerDied }

func (e *OwnerDiedError) Is(target error) bool { return target == ErrOwnerDied }

// LossCause explains why an object cannot be reconstructed.
type LossCause string

const (
	LossNoReplicas       LossCause = "no_replicas"
	LossMissingInput     LossCause = "missing_input"
	LossNoLineage        LossCause = "no_lineage"
	LossLineageTrimmed   LossCause = "lineage_trimmed"
	LossNonDeterministic LossCause = "non_deterministic"
	LossRetryExhausted   LossCause = "retry_exhausted"
	LossOwnerDied        LossCause = "owner_died"
	LossCycle            LossCause = "lineage_cycle"
)

// ObjectLostError is delivered to tasks waiting on an object whose replicas are
// gone and whose lineage cannot be replayed.
type ObjectLostError struct {
	Object ObjectID
	Cause  LossCause
	Task   TaskID
	Detail string
	Err    error
}

func (e *ObjectLostError) Error() string {
	detail := e.Detail
	if detail == "" {
		detail = string(e.Cause)
	}
	if e.Task != "" {
		return fmt.Sprintf("ownership: object %s lost (%s) while reconstructing task %s: %s",
			e.Object, e.Cause, e.Task, detail)
	}
	return fmt.Sprintf("ownership: object %s lost (%s): %s", e.Object, e.Cause, detail)
}

func (e *ObjectLostError) Kind() ErrorKind { return ErrorKindObjectLost }

func (e *ObjectLostError) Is(target error) bool { return target == ErrObjectLost }

func (e *ObjectLostError) Unwrap() error { return e.Err }

// RetryLimitError is wrapped by an ObjectLostError with LossRetryExhausted.
type RetryLimitError struct {
	Task       TaskID
	Object     ObjectID
	Used       int
	MaxRetries int
}

func (e *RetryLimitError) Error() string {
	return fmt.Sprintf("ownership: task %s exhausted retries (%d/%d) while reconstructing %s",
		e.Task, e.Used, e.MaxRetries, e.Object)
}

// LineageBudgetError describes a lineage entry that could not be retained
// because the global budget is already full of pinned entries.
type LineageBudgetError struct {
	Object   ObjectID
	Required int64
	Used     int64
	Budget   int64
}

func (e *LineageBudgetError) Error() string {
	return fmt.Sprintf("ownership: lineage for %s needs %d bytes but budget is %d (used %d)",
		e.Object, e.Required, e.Budget, e.Used)
}
