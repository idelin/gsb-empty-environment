package workflow

import (
	"errors"
	"fmt"
)

var (
	ErrNonDeterministicWorkflow = errors.New("workflow: non-deterministic execution")
	ErrNonDeterministic         = ErrNonDeterministicWorkflow
	ErrIncompatibleVersion      = errors.New("workflow: incompatible version")
	ErrVersionConflict          = ErrIncompatibleVersion
	ErrUnsupportedVersion       = ErrIncompatibleVersion
	ErrActivityTimeout          = errors.New("workflow: activity timeout")
	ErrScheduleToStartTimeout   = errors.New("workflow: activity schedule-to-start timeout")
	ErrStartToCloseTimeout      = errors.New("workflow: activity start-to-close timeout")
	ErrScheduleToCloseTimeout   = errors.New("workflow: activity schedule-to-close timeout")
	ErrHeartbeatTimeout         = errors.New("workflow: activity heartbeat timeout")
	ErrNonRetryable             = errors.New("workflow: non-retryable failure")
	ErrInvalidState             = errors.New("workflow: invalid state transition")
	ErrWorkflowCanceled         = errors.New("workflow: canceled")
	ErrCanceled                 = ErrWorkflowCanceled
	ErrTerminalWorkflow         = errors.New("workflow: workflow is already terminal")
	ErrNonMonotonicEvent        = errors.New("workflow: event id must be monotonically increasing")
)

// NonDeterminismError is an alias for NonDeterministicError.
type NonDeterminismError = NonDeterministicError

// NonDeterministicError describes the exact replay position at which workflow
// commands and history diverged.
type NonDeterministicError struct {
	HistoryIndex int
	CommandIndex int
	Expected     CommandType
	Actual       EventType
	Detail       string
}

func (e *NonDeterministicError) Error() string {
	if e == nil {
		return ErrNonDeterministicWorkflow.Error()
	}
	if e.Detail != "" {
		return fmt.Sprintf("%s: history event %d, command %d: expected %s, got %s: %s",
			ErrNonDeterministicWorkflow, e.HistoryIndex, e.CommandIndex, e.Expected, e.Actual, e.Detail)
	}
	return fmt.Sprintf("%s: history event %d, command %d: expected %s, got %s",
		ErrNonDeterministicWorkflow, e.HistoryIndex, e.CommandIndex, e.Expected, e.Actual)
}

func (e *NonDeterministicError) Unwrap() error {
	return ErrNonDeterministicWorkflow
}

// VersionError indicates that a recorded patch marker is outside the range
// accepted by the current workflow code.
type VersionError struct {
	ChangeID     string
	Version      int
	MinSupported int
	MaxSupported int
}

func (e *VersionError) Error() string {
	if e == nil {
		return ErrIncompatibleVersion.Error()
	}
	return fmt.Sprintf("%s: change %q recorded version %d is outside [%d, %d]",
		ErrIncompatibleVersion, e.ChangeID, e.Version, e.MinSupported, e.MaxSupported)
}

func (e *VersionError) Is(target error) bool {
	return target == ErrIncompatibleVersion || target == ErrNonDeterministicWorkflow
}

func (e *VersionError) Unwrap() error {
	return ErrIncompatibleVersion
}

// NonRetryableError marks an activity failure that must not be retried.
type NonRetryableError struct {
	Err         error
	TypeName    string
	FailureType string
}

func (e *NonRetryableError) Error() string {
	if e == nil {
		return "workflow: non-retryable error"
	}
	if e.Err == nil {
		if e.typeName() != "" {
			return "workflow: non-retryable error: " + e.typeName()
		}
		return "workflow: non-retryable error"
	}
	if e.typeName() != "" {
		return fmt.Sprintf("%s: %v", e.typeName(), e.Err)
	}
	return e.Err.Error()
}

func (e *NonRetryableError) typeName() string {
	if e == nil {
		return ""
	}
	if e.TypeName != "" {
		return e.TypeName
	}
	return e.FailureType
}

func (e *NonRetryableError) Unwrap() error {
	if e == nil {
		return nil
	}
	return e.Err
}

func (e *NonRetryableError) NonRetryable() bool {
	return true
}

func (e *NonRetryableError) Is(target error) bool {
	return target == ErrNonRetryable
}

// NewNonRetryableError wraps an error or string so an activity retry policy
// stops immediately.
func NewNonRetryableError(value interface{}) error {
	switch err := value.(type) {
	case string:
		return &NonRetryableError{Err: errors.New(err)}
	case error:
		return &NonRetryableError{Err: err}
	case nil:
		return &NonRetryableError{}
	default:
		return &NonRetryableError{Err: fmt.Errorf("%v", value)}
	}
}

// NewNonRetryableErrorOfType wraps err with a failure type used by
// RetryPolicy.NonRetryableErrors.
func NewNonRetryableErrorOfType(typeName string, err error) error {
	return &NonRetryableError{Err: err, TypeName: typeName, FailureType: typeName}
}

// ActivityTimeoutError describes which independent activity timeout elapsed.
type ActivityTimeoutError struct {
	TimeoutType TimeoutType
	ActivityID  string
	Attempt     int
}

func (e *ActivityTimeoutError) Error() string {
	if e == nil {
		return ErrActivityTimeout.Error()
	}
	return fmt.Sprintf("%s: %s for activity %q on attempt %d",
		ErrActivityTimeout, e.TimeoutType, e.ActivityID, e.Attempt)
}

func (e *ActivityTimeoutError) Unwrap() error {
	return ErrActivityTimeout
}

func (e *ActivityTimeoutError) Is(target error) bool {
	if target == ErrActivityTimeout {
		return true
	}
	switch e.TimeoutType {
	case TimeoutTypeScheduleToStart:
		return target == ErrScheduleToStartTimeout
	case TimeoutTypeStartToClose:
		return target == ErrStartToCloseTimeout
	case TimeoutTypeScheduleToClose:
		return target == ErrScheduleToCloseTimeout
	case TimeoutTypeHeartbeat:
		return target == ErrHeartbeatTimeout
	default:
		return false
	}
}

// IsNonRetryable reports whether err must terminate an activity retry loop.
func IsNonRetryable(err error) bool {
	if err == nil {
		return false
	}
	var explicitly interface{ NonRetryable() bool }
	if errors.As(err, &explicitly) && explicitly.NonRetryable() {
		return true
	}
	var nonRetryable *NonRetryableError
	return errors.As(err, &nonRetryable)
}
