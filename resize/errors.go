package resize

import (
	"errors"
	"fmt"
)

// Sentinel errors allow callers to classify failures with errors.Is.
var (
	// ErrPodNotFound is returned when a resize references an unregistered pod.
	ErrPodNotFound = errors.New("resize: pod is not registered on this node coordinator")
	// ErrPodExists is returned by RegisterPod for a duplicate key.
	ErrPodExists = errors.New("resize: pod already registered")
	// ErrPodResizeActive is returned when a pod already has an outstanding
	// Proposed/InProgress/Deferred attempt.
	ErrPodResizeActive = errors.New("resize: pod already has an active resize attempt")
	// ErrInvalidRequest wraps malformed requests or resource specs.
	ErrInvalidRequest = errors.New("resize: invalid resize request")
	// ErrImmutableField marks modification of an immutable pod/container field.
	ErrImmutableField = errors.New("resize: immutable field modification rejected")
	// ErrQoSClassChanged marks a runtime QoS class transition.
	ErrQoSClassChanged = errors.New("resize: QoS class change rejected")
	// ErrContainerSetDrift marks add/remove/reorder-of-identity containers.
	ErrContainerSetDrift = errors.New("resize: container set drift rejected")
	// ErrCapacityExceeded marks node capacity oversell; normally the request is
	// deferred rather than returned as an error.
	ErrCapacityExceeded = errors.New("resize: node free capacity insufficient")
	// ErrMemorySafety marks a memory shrink that violates the usage margin.
	ErrMemorySafety = errors.New("resize: memory shrink safety precheck failed")
	// ErrRuntimeApply marks a cgroup/runtime mutation failure.
	ErrRuntimeApply = errors.New("resize: runtime resource update failed")
	// ErrRolledBack marks an attempt whose forward actions were compensated.
	ErrRolledBack = errors.New("resize: resize attempt rolled back to previous view")
)

// FieldViolation describes one immutable-field drift.
type FieldViolation struct {
	Field string `json:"field"`
	Old   string `json:"old"`
	New   string `json:"new"`
}

func (v FieldViolation) String() string {
	return fmt.Sprintf("%s: %q -> %q", v.Field, v.Old, v.New)
}

// ValidationError aggregates request validation violations. It wraps
// ErrInvalidRequest and, for immutable drift, ErrImmutableField /
// ErrContainerSetDrift so errors.Is works across classifications.
type ValidationError struct {
	Kind       Reason           `json:"kind"`
	Violations []FieldViolation `json:"violations"`
	Cause      error            `json:"-"`
}

func (e *ValidationError) Error() string {
	if len(e.Violations) == 0 {
		if e.Cause != nil {
			return e.Cause.Error()
		}
		return "resize: validation failed"
	}
	msg := "resize: validation rejected: "
	for i, v := range e.Violations {
		if i > 0 {
			msg += "; "
		}
		msg += v.String()
	}
	return msg
}

// Unwrap exposes the classification sentinel.
func (e *ValidationError) Unwrap() error {
	if e.Cause != nil {
		return e.Cause
	}
	return ErrInvalidRequest
}

// QoSChangeError reports a rejected QoS class transition.
type QoSChangeError struct {
	From QoSClass `json:"from"`
	To   QoSClass `json:"to"`
}

func (e *QoSChangeError) Error() string {
	return fmt.Sprintf("resize: QoS class cannot change at runtime: %s -> %s", e.From, e.To)
}

// Unwrap returns ErrQoSClassChanged.
func (e *QoSChangeError) Unwrap() error { return ErrQoSClassChanged }

// CapacityError describes an oversell decision with exact arithmetic.
type CapacityError struct {
	Node               string    `json:"node"`
	Needed             Resources `json:"neededDelta"`
	Free               Resources `json:"free"`
	ProjectedAllocated Resources `json:"projectedAllocated"`
	Capacity           Resources `json:"capacity"`
}

func (e *CapacityError) Error() string {
	return fmt.Sprintf("resize: node %s capacity exceeded: need delta %s but free %s (projected %s / capacity %s)",
		e.Node, e.Needed, e.Free, e.ProjectedAllocated, e.Capacity)
}

// Unwrap returns ErrCapacityExceeded.
func (e *CapacityError) Unwrap() error { return ErrCapacityExceeded }

// MemorySafetyError reports that current memory usage leaves insufficient
// headroom for the requested new memory limit.
type MemorySafetyError struct {
	Container    string  `json:"container"`
	CurrentUsage int64   `json:"currentUsageBytes"`
	NewLimit     int64   `json:"newLimitBytes"`
	Margin       float64 `json:"margin"`
	SafeUsage    int64   `json:"safeUsageBytes"`
}

func (e *MemorySafetyError) Error() string {
	return fmt.Sprintf("resize: container %q memory usage %d bytes exceeds safe threshold %d for new limit %d (margin %.2f)",
		e.Container, e.CurrentUsage, e.SafeUsage, e.NewLimit, e.Margin)
}

// Unwrap returns ErrMemorySafety.
func (e *MemorySafetyError) Unwrap() error { return ErrMemorySafety }

// ApplyError marks a failed runtime mutation for one container/operation.
type ApplyError struct {
	Container string `json:"container"`
	Operation string `json:"operation"`
	Err       error  `json:"-"`
}

func (e *ApplyError) Error() string {
	return fmt.Sprintf("resize: %s for container %q failed: %v", e.Operation, e.Container, e.Err)
}

// Unwrap returns the underlying runtime error.
func (e *ApplyError) Unwrap() error { return e.Err }

// CompensationError records a failed rollback action.
type CompensationError struct {
	Container string `json:"container"`
	Operation string `json:"operation"`
	Err       error  `json:"-"`
}

func (e *CompensationError) Error() string {
	return fmt.Sprintf("resize: compensation %s for container %q failed: %v", e.Operation, e.Container, e.Err)
}

// RollbackError is returned when a resize could not complete and the
// coordinator compensated every applied forward action.
type RollbackError struct {
	Cause              error               `json:"-"`
	CompensationErrors []CompensationError `json:"compensationErrors,omitempty"`
}

func (e *RollbackError) Error() string {
	msg := "resize: attempt rolled back"
	if e.Cause != nil {
		msg += ": " + e.Cause.Error()
	}
	if len(e.CompensationErrors) > 0 {
		msg += fmt.Sprintf(" (%d compensation error(s))", len(e.CompensationErrors))
	}
	return msg
}

// Unwrap returns the original failure so errors.Is/As can reach it.
func (e *RollbackError) Unwrap() error { return e.Cause }

// Is reports ErrRolledBack for any RollbackError.
func (e *RollbackError) Is(target error) bool { return target == ErrRolledBack }

// AsRollback is a helper for tests/callers.
func AsRollback(err error) (*RollbackError, bool) {
	var rb *RollbackError
	if errors.As(err, &rb) {
		return rb, true
	}
	return nil, false
}

// classifyReason maps a buildPlan/validation error to a machine-readable Reason.
func classifyReason(err error) Reason {
	var ve *ValidationError
	if errors.As(err, &ve) && ve.Kind != "" {
		return ve.Kind
	}
	var qe *QoSChangeError
	if errors.As(err, &qe) {
		return ReasonQoSChanged
	}
	switch {
	case errors.Is(err, ErrContainerSetDrift):
		return ReasonContainerSetDrift
	case errors.Is(err, ErrImmutableField):
		return ReasonImmutableField
	case errors.Is(err, ErrQoSClassChanged):
		return ReasonQoSChanged
	default:
		return ReasonInvalidSpec
	}
}
