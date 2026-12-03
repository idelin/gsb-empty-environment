package saga

import (
	"context"
	"errors"
	"fmt"
	"time"
)

// FailureClass tells the orchestrator whether a step failure is worth
// retrying. Transient failures are retried according to the effective retry
// policy. Permanent failures are business rejections: before the pivot
// transaction is committed they immediately start backward recovery.
type FailureClass string

const (
	TransientFailure FailureClass = "transient"
	PermanentFailure FailureClass = "permanent"
)

type classifiedError struct {
	class FailureClass
	err   error
}

func (e *classifiedError) Error() string {
	return fmt.Sprintf("%s failure: %v", e.class, e.err)
}

func (e *classifiedError) Unwrap() error {
	return e.err
}

// Transient marks err as retryable. It returns nil when err is nil.
func Transient(err error) error {
	if err == nil {
		return nil
	}
	return &classifiedError{class: TransientFailure, err: err}
}

// Permanent marks err as a non-retryable business rejection. It returns nil
// when err is nil.
func Permanent(err error) error {
	if err == nil {
		return nil
	}
	return &classifiedError{class: PermanentFailure, err: err}
}

// Retryable is an alias for Transient.
func Retryable(err error) error {
	return Transient(err)
}

// Unrecoverable is an alias for Permanent.
func Unrecoverable(err error) error {
	return Permanent(err)
}

// FailureClassOf reports the explicit classification carried by err. Errors
// without an explicit classification are classified by fallback. The default
// engine classifier treats unclassified errors as permanent, which prevents a
// long-running saga from silently retrying a business rejection forever.
func FailureClassOf(err error, fallback func(error) FailureClass) FailureClass {
	if err == nil {
		return ""
	}
	var classified *classifiedError
	if errors.As(err, &classified) {
		return classified.class
	}
	if fallback != nil {
		return fallback(err)
	}
	return PermanentFailure
}

// RetryPolicy controls attempts for one forward or one compensation action.
// MaxAttempts includes the first attempt. A value of 0 means one attempt and a
// negative value means unlimited attempts. InitialDelay is the delay after the
// first failed attempt; subsequent delays grow by Multiplier up to MaxDelay.
type RetryPolicy struct {
	MaxAttempts  int
	InitialDelay time.Duration
	MaxDelay     time.Duration
	Multiplier   float64
}

func (p RetryPolicy) maxAttempts() int {
	if p.MaxAttempts == 0 {
		return 1
	}
	if p.MaxAttempts < 0 {
		return 0 // unlimited
	}
	return p.MaxAttempts
}

func (p RetryPolicy) delay(failedAttempt int) time.Duration {
	if p.InitialDelay <= 0 {
		return 0
	}
	delay := p.InitialDelay
	multiplier := p.Multiplier
	if multiplier <= 0 {
		multiplier = 2
	}
	for i := 1; i < failedAttempt; i++ {
		next := time.Duration(float64(delay) * multiplier)
		if next <= 0 || (p.MaxDelay > 0 && next > p.MaxDelay) {
			if p.MaxDelay > 0 {
				delay = p.MaxDelay
			}
			break
		}
		delay = next
	}
	if p.MaxDelay > 0 && delay > p.MaxDelay {
		delay = p.MaxDelay
	}
	return delay
}

// Action is a forward or compensation action. Scope carries the stable
// idempotency key that an action should use when talking to an external
// resource. The key does not change between attempts or process restarts.
type Action func(ctx context.Context, scope *Scope) error

// Scope is the durable identity of one action invocation.
type Scope struct {
	SagaID         string
	StepID         string
	Attempt        int
	Compensation   bool
	IdempotencyKey string
}

// Step is either a leaf action pair or an inline nested saga. Exactly one of
// Forward and Saga must be set. A nested saga's leaves participate in the
// outer saga's global reverse compensation order.
type Step struct {
	ID                 string
	Forward            Action
	Compensate         Action
	ForwardPolicy      *RetryPolicy
	CompensationPolicy *RetryPolicy
	Saga               *Definition
}

// Stage is an ordered group. Parallel stages fan every step out concurrently;
// non-parallel stages run steps sequentially.
type Stage struct {
	ID       string
	Parallel bool
	Steps    []Step
}

// Definition describes one saga. PivotStep is a relative leaf path such as
// "commit/charge" (a unique leaf ID such as "charge" is also accepted). Once a
// declared pivot leaf succeeds, the entire run becomes irreversible: later
// failures can only be retried forward and never trigger backward recovery.
// Paths are formed as stage ID + "/" + step ID, with nested saga step IDs
// inserted at the nesting point.
type Definition struct {
	Name               string
	Stages             []Stage
	PivotStep          string
	ForwardPolicy      RetryPolicy
	CompensationPolicy RetryPolicy
}

// Status is the high-level outcome recorded by the engine.
type Status string

const (
	StatusRunning             Status = "running"
	StatusCompensating        Status = "compensating"
	StatusCommitted           Status = "committed"
	StatusCompensated         Status = "compensated"
	StatusForwardOnlyStalled  Status = "forward_only_stalled"
	StatusCompensationStalled Status = "compensation_stalled"
)

// StepResult is the reconstructed durable view of a leaf.
type StepResult struct {
	StepID               string
	ForwardAttempts      int
	CompensationAttempts int
	SuccessSeq           int64
	Succeeded            bool
	Compensated          bool
}

// Result is returned for both successful and failed orchestration attempts.
// History contains every durable record observed or written during this run.
type Result struct {
	SagaID       string
	Definition   string
	Status       Status
	PivotReached bool
	Steps        []StepResult
	History      []Record
}

// EventType identifies a write-ahead journal record.
type EventType string

const (
	EventSagaStarted            EventType = "saga_started"
	EventStepStarted            EventType = "step_started"
	EventStepSucceeded          EventType = "step_succeeded"
	EventStepFailed             EventType = "step_failed"
	EventCompensationStarted    EventType = "compensation_started"
	EventCompensationSucceeded  EventType = "compensation_succeeded"
	EventCompensationSkipped    EventType = "compensation_skipped"
	EventCompensationFailed     EventType = "compensation_failed"
	EventSagaCompensating       EventType = "saga_compensating"
	EventPivotReached           EventType = "pivot_reached"
	EventSagaCommitted          EventType = "saga_committed"
	EventSagaCompensated        EventType = "saga_compensated"
	EventSagaForwardOnlyStalled EventType = "saga_forward_only_stalled"
)

// Record is one durable entry in the write-ahead log. Seq is monotonically
// increasing within a saga and is also the completion order used to sort
// backward compensation.
type Record struct {
	Version      int          `json:"version"`
	Seq          int64        `json:"seq"`
	At           time.Time    `json:"at"`
	SagaID       string       `json:"saga_id"`
	Definition   string       `json:"definition"`
	Type         EventType    `json:"type"`
	StepID       string       `json:"step_id,omitempty"`
	Attempt      int          `json:"attempt,omitempty"`
	FailureClass FailureClass `json:"failure_class,omitempty"`
	Error        string       `json:"error,omitempty"`
	Detail       string       `json:"detail,omitempty"`
}

const recordVersion = 1

var (
	// ErrInvalidDefinition is returned when a saga definition cannot be
	// compiled into a deterministic execution plan.
	ErrInvalidDefinition = errors.New("saga: invalid definition")
	// ErrDefinitionMismatch is returned when a journal belongs to a different
	// saga definition than the one supplied for recovery.
	ErrDefinitionMismatch = errors.New("saga: definition mismatch")
	// ErrForwardOnlyStalled means the pivot boundary was crossed and the
	// remaining forward work exhausted its retry budget. Backward recovery is
	// forbidden in this state.
	ErrForwardOnlyStalled = errors.New("saga: forward-only run stalled after pivot")
	// ErrCompensationStalled means a compensation action could not complete
	// within its retry policy. Earlier completed steps are deliberately left
	// uncompensated because compensation order must never be skipped.
	ErrCompensationStalled = errors.New("saga: compensation stalled")
)
