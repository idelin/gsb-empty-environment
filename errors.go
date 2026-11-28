package gang

import (
	"errors"
	"fmt"
)

var (
	// ErrInvalidJob is returned when a job declaration is internally inconsistent.
	ErrInvalidJob = errors.New("gang: invalid job")
	// ErrInsufficientResources means that the cluster cannot currently host the gang.
	ErrInsufficientResources = errors.New("gang: insufficient resources")
	// ErrTopologyUnsatisfiable means that enough GPUs exist, but the requested
	// topology hard constraint cannot be met.
	ErrTopologyUnsatisfiable = errors.New("gang: topology requirement cannot be satisfied")
	// ErrPreemptionBudgetExceeded means that a feasible victim set exists, but
	// its checkpoint-age sunk cost exceeds the configured budget.
	ErrPreemptionBudgetExceeded = errors.New("gang: preemption cost budget exceeded")
	// ErrNoFeasiblePreemption means that no lower-priority, whole-job victim set
	// can make the target gang schedulable.
	ErrNoFeasiblePreemption = errors.New("gang: no feasible preemption victim set")
	// ErrDuplicateJob is returned when a job ID is submitted twice.
	ErrDuplicateJob = errors.New("gang: duplicate job")
	// ErrJobNotFound is returned for operations on an unknown job.
	ErrJobNotFound = errors.New("gang: job not found")
)

// PlacementError carries a stable error class plus a human-readable explanation.
type PlacementError struct {
	Code   error
	JobID  string
	Detail string
}

func (e *PlacementError) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.JobID == "" {
		return fmt.Sprintf("%v: %s", e.Code, e.Detail)
	}
	return fmt.Sprintf("%v: job %q: %s", e.Code, e.JobID, e.Detail)
}

// Unwrap makes errors.Is(err, ErrInsufficientResources) work as expected.
func (e *PlacementError) Unwrap() error {
	if e == nil {
		return nil
	}
	return e.Code
}

func placementError(code error, job Job, detail string) error {
	return &PlacementError{Code: code, JobID: job.ID, Detail: detail}
}
