package workflow

import (
	"context"
	"errors"
	"fmt"
	"math"
	"sync"
	"time"
)

// ActivityState is the externally visible state of one activity attempt
// series.
type ActivityState string

const (
	ActivityStateScheduled ActivityState = "scheduled"
	ActivityStateRunning   ActivityState = "running"
	ActivityStateCanceling ActivityState = "canceling"
	ActivityStateCompleted ActivityState = "completed"
	ActivityStateFailed    ActivityState = "failed"
	ActivityStateTimedOut  ActivityState = "timed-out"
	ActivityStateCanceled  ActivityState = "canceled"
	ActivityStateAbandoned ActivityState = "abandoned"
)

const (
	ActivityScheduled = ActivityStateScheduled
	ActivityRunning   = ActivityStateRunning
	ActivityCanceling = ActivityStateCanceling
	ActivityCompleted = ActivityStateCompleted
	ActivityFailed    = ActivityStateFailed
	ActivityTimedOut  = ActivityStateTimedOut
	ActivityCanceled  = ActivityStateCanceled
	ActivityAbandoned = ActivityStateAbandoned
)

// RetryPolicy configures exponential backoff for activity attempts.
type RetryPolicy struct {
	InitialInterval    time.Duration
	BackoffCoefficient float64
	BackoffCoeff       float64
	MaximumInterval    time.Duration
	MaxAttempts        int
	MaximumAttempts    int
	NonRetryableErrors []string
}

func (p RetryPolicy) coefficient() float64 {
	coefficient := p.BackoffCoefficient
	if coefficient == 0 {
		coefficient = p.BackoffCoeff
	}
	if coefficient <= 0 {
		coefficient = 1
	}
	return coefficient
}

func (p RetryPolicy) maxAttempts() int {
	if p.MaxAttempts > 0 {
		return p.MaxAttempts
	}
	if p.MaximumAttempts > 0 {
		return p.MaximumAttempts
	}
	if p.isZero() {
		return 1
	}
	return 0
}

func (p RetryPolicy) isZero() bool {
	return p.InitialInterval == 0 &&
		p.BackoffCoefficient == 0 &&
		p.BackoffCoeff == 0 &&
		p.MaximumInterval == 0 &&
		p.MaxAttempts == 0 &&
		p.MaximumAttempts == 0 &&
		len(p.NonRetryableErrors) == 0
}

// NextBackoff returns the delay before the next attempt. attempt is the attempt
// that just failed, starting at one.
func (p RetryPolicy) NextBackoff(attempt int) time.Duration {
	if p.InitialInterval <= 0 {
		return 0
	}
	if attempt < 1 {
		attempt = 1
	}
	exponent := attempt - 1
	delay := float64(p.InitialInterval) * math.Pow(p.coefficient(), float64(exponent))
	if delay > float64(math.MaxInt64) {
		delay = float64(math.MaxInt64)
	}
	result := time.Duration(delay)
	if p.MaximumInterval > 0 && result > p.MaximumInterval {
		result = p.MaximumInterval
	}
	return result
}

// ShouldRetry checks attempt limits and failure classification.
func (p RetryPolicy) ShouldRetry(attempt int, err error) bool {
	if IsNonRetryable(err) {
		return false
	}
	maxAttempts := p.maxAttempts()
	if maxAttempts > 0 && attempt >= maxAttempts {
		return false
	}
	failureType := errorType(err)
	failureMessage := ""
	if err != nil {
		failureMessage = err.Error()
	}
	for _, blocked := range p.NonRetryableErrors {
		if blocked == failureType || (failureMessage != "" && blocked == failureMessage) {
			return false
		}
	}
	return true
}

// NextRetryDelay is an alias for NextBackoff.
func (p RetryPolicy) NextRetryDelay(attempt int) time.Duration {
	return p.NextBackoff(attempt)
}

func (p RetryPolicy) RetryDelay(attempt int) time.Duration {
	return p.NextBackoff(attempt)
}

func (p RetryPolicy) CanRetry(attempt int, err error) bool {
	return p.ShouldRetry(attempt, err)
}

func errorType(err error) string {
	if err == nil {
		return ""
	}
	var typed interface{ Type() string }
	if errors.As(err, &typed) {
		if value := typed.Type(); value != "" {
			return value
		}
	}
	var named *NonRetryableError
	if errors.As(err, &named) && named.typeName() != "" {
		return named.typeName()
	}
	return ""
}

// ActivityExecution is a deterministic activity timeout, retry and
// cancellation state machine.
type ActivityExecution struct {
	ID               string
	Type             string
	Options          ActivityOptions
	CancellationType CancellationType

	State   ActivityState
	Attempt int

	ScheduledAt        time.Time
	AttemptScheduledAt time.Time
	StartedAt          time.Time
	LastHeartbeatAt    time.Time
	NextRetryAt        time.Time

	HeartbeatDetails []byte
	Result           []byte
	LastError        error
	LastTimeout      TimeoutType

	mu           sync.Mutex
	cancellation *CancellationState
	replayer     *Replayer
	clockNow     time.Time
	virtualClock bool
}

// ActivityStateMachine is an alias for ActivityExecution.
type ActivityStateMachine = ActivityExecution

// Activity is an alias for ActivityExecution.
type Activity = ActivityExecution

func NewActivityExecution(options ActivityOptions, at ...time.Time) *ActivityExecution {
	now := time.Now()
	if len(at) > 0 {
		now = at[0]
	}
	activity := NewActivityExecutionAt(options, now)
	if len(at) == 0 {
		activity.virtualClock = false
	}
	return activity
}

func NewActivityExecutionAt(options ActivityOptions, now time.Time) *ActivityExecution {
	if now.IsZero() {
		now = time.Now()
	}
	options = normalizeActivityOptions(options)
	return &ActivityExecution{
		ID:                 options.activityID(),
		Type:               options.activityType(),
		Options:            options,
		CancellationType:   defaultCancellationType(options.CancellationType),
		State:              ActivityStateScheduled,
		Attempt:            1,
		ScheduledAt:        now,
		AttemptScheduledAt: now,
		cancellation:       NewCancellationState(),
		clockNow:           now,
		virtualClock:       true,
	}
}

func NewActivityStateMachine(options ActivityOptions, at ...time.Time) *ActivityExecution {
	return NewActivityExecution(options, at...)
}

func NewActivity(options ActivityOptions, at ...time.Time) *ActivityExecution {
	return NewActivityExecution(options, at...)
}

func normalizeActivityOptions(options ActivityOptions) ActivityOptions {
	if options.ScheduleToStartTimeout == 0 {
		options.ScheduleToStartTimeout = options.ScheduleToStart
	}
	if options.StartToCloseTimeout == 0 {
		options.StartToCloseTimeout = options.StartToClose
	}
	if options.ScheduleToCloseTimeout == 0 {
		options.ScheduleToCloseTimeout = options.ScheduleToClose
	}
	if options.HeartbeatTimeout == 0 {
		options.HeartbeatTimeout = options.Heartbeat
	}
	return options
}

func newActivityExecution(options ActivityOptions, replayer *Replayer) *ActivityExecution {
	activity := NewActivityExecution(options)
	activity.replayer = replayer
	return activity
}

func (a *ActivityExecution) activityOptions() ActivityOptions {
	if a == nil {
		return ActivityOptions{}
	}
	return a.Options
}

// Start moves a scheduled attempt to running.
func (a *ActivityExecution) Start(at ...time.Time) error {
	if a == nil {
		return ErrInvalidState
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.resolveTimeLocked(at)
	if a.State != ActivityStateScheduled {
		return fmt.Errorf("%w: cannot start activity in state %s", ErrInvalidState, a.State)
	}
	if timeout, elapsed := a.elapsedTimeoutLocked(now); elapsed {
		return a.applyTimeoutLocked(now, timeout)
	}
	a.State = ActivityStateRunning
	a.StartedAt = now
	a.LastHeartbeatAt = now
	return nil
}

func (a *ActivityExecution) StartAt(now time.Time) error {
	return a.Start(now)
}

func (a *ActivityExecution) StartActivity(at ...time.Time) error {
	return a.Start(at...)
}

// Heartbeat records progress, resets the heartbeat timeout, and preserves the
// latest details for any retry. Accepted arguments are optional []byte details
// and an optional time.Time clock value.
func (a *ActivityExecution) Heartbeat(args ...interface{}) error {
	var details []byte
	var now time.Time
	for _, arg := range args {
		switch value := arg.(type) {
		case []byte:
			details = cloneBytes(value)
		case string:
			details = []byte(value)
		case time.Time:
			now = value
		default:
			return fmt.Errorf("workflow: unsupported Heartbeat argument %T", value)
		}
	}
	if now.IsZero() {
		now = a.Now()
	}
	return a.HeartbeatAt(now, details)
}

func (a *ActivityExecution) HeartbeatAt(now time.Time, details []byte) error {
	if a == nil {
		return ErrInvalidState
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now = a.resolveTimeLocked([]time.Time{now})
	if a.State != ActivityStateRunning {
		return fmt.Errorf("%w: cannot heartbeat activity in state %s", ErrInvalidState, a.State)
	}
	if timeout, elapsed := a.elapsedTimeoutLocked(now); elapsed {
		return a.applyTimeoutLocked(now, timeout)
	}
	a.LastHeartbeatAt = now
	if details != nil {
		a.HeartbeatDetails = cloneBytes(details)
	}
	return nil
}

// Complete terminates the activity successfully.
func (a *ActivityExecution) Complete(result ...[]byte) error {
	var payload []byte
	if len(result) > 0 {
		payload = cloneBytes(result[0])
	}
	return a.CompleteAt(a.Now(), payload)
}

func (a *ActivityExecution) CompleteAt(now time.Time, result []byte) error {
	if a == nil {
		return ErrInvalidState
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now = a.resolveTimeLocked([]time.Time{now})
	if a.State != ActivityStateRunning && a.State != ActivityStateCanceling {
		return fmt.Errorf("%w: cannot complete activity in state %s", ErrInvalidState, a.State)
	}
	if timeout, elapsed := a.elapsedTimeoutLocked(now); elapsed {
		return a.applyTimeoutLocked(now, timeout)
	}
	a.State = ActivityStateCompleted
	a.Result = cloneBytes(result)
	a.cancellation.close()
	return nil
}

// Fail reports an activity failure. Retryable failures transition back to
// scheduled with exponential backoff; non-retryable failures terminate.
func (a *ActivityExecution) Fail(err error) error {
	return a.FailAt(a.Now(), err)
}

func (a *ActivityExecution) FailAt(now time.Time, err error) error {
	if a == nil {
		return ErrInvalidState
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now = a.resolveTimeLocked([]time.Time{now})
	if a.State != ActivityStateRunning && a.State != ActivityStateCanceling {
		return fmt.Errorf("%w: cannot fail activity in state %s", ErrInvalidState, a.State)
	}
	a.handleFailureLocked(now, err, "")
	return nil
}

// CheckTimeout applies the earliest elapsed timeout. The returned bool is true
// when a timeout fired, even if the activity was rescheduled for retry.
func (a *ActivityExecution) CheckTimeout(at ...time.Time) (TimeoutType, bool) {
	if a == nil {
		return "", false
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.resolveTimeLocked(at)
	timeout, elapsed := a.elapsedTimeoutLocked(now)
	if !elapsed {
		return "", false
	}
	_ = a.applyTimeoutLocked(now, timeout)
	return timeout, true
}

func (a *ActivityExecution) Poll(now ...time.Time) (TimeoutType, bool) {
	return a.CheckTimeout(now...)
}

func (a *ActivityExecution) Tick(now ...time.Time) error {
	timeout, elapsed := a.CheckTimeout(now...)
	if elapsed {
		return &ActivityTimeoutError{
			TimeoutType: timeout,
			ActivityID:  a.ID,
			Attempt:     a.Attempt,
		}
	}
	return nil
}

func (a *ActivityExecution) HandleTimeout(now ...time.Time) error {
	return a.Tick(now...)
}

// Now returns the activity's logical clock.
func (a *ActivityExecution) Now() time.Time {
	if a == nil {
		return time.Now()
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.virtualClock {
		return a.clockNow
	}
	return time.Now()
}

// Advance moves the activity's logical clock and returns the new time.
func (a *ActivityExecution) Advance(duration time.Duration) time.Time {
	if a == nil {
		return time.Now()
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.clockNow.IsZero() {
		a.clockNow = time.Now()
	}
	if !a.virtualClock {
		a.clockNow = time.Now()
		a.virtualClock = true
	}
	a.clockNow = a.clockNow.Add(duration)
	return a.clockNow
}

func (a *ActivityExecution) resolveTimeLocked(at []time.Time) time.Time {
	if len(at) > 0 && !at[0].IsZero() {
		a.clockNow = at[0]
		a.virtualClock = true
		return a.clockNow
	}
	if !a.virtualClock {
		a.clockNow = time.Now()
		return a.clockNow
	}
	if a.clockNow.IsZero() {
		a.clockNow = time.Now()
	}
	return a.clockNow
}

func (a *ActivityExecution) elapsedTimeoutLocked(now time.Time) (TimeoutType, bool) {
	if a.isTerminalLocked() {
		return "", false
	}
	var (
		selected TimeoutType
		deadline time.Time
	)
	consider := func(timeoutType TimeoutType, candidate time.Time) {
		if now.Before(candidate) {
			return
		}
		if selected == "" || candidate.Before(deadline) {
			selected = timeoutType
			deadline = candidate
		}
	}
	if a.Options.ScheduleToCloseTimeout > 0 {
		consider(TimeoutTypeScheduleToClose, a.ScheduledAt.Add(a.Options.ScheduleToCloseTimeout))
	}
	switch a.State {
	case ActivityStateScheduled:
		if a.Options.ScheduleToStartTimeout > 0 {
			consider(TimeoutTypeScheduleToStart, a.AttemptScheduledAt.Add(a.Options.ScheduleToStartTimeout))
		}
	case ActivityStateRunning:
		if a.Options.HeartbeatTimeout > 0 {
			heartbeatFrom := a.LastHeartbeatAt
			if heartbeatFrom.IsZero() {
				heartbeatFrom = a.StartedAt
			}
			consider(TimeoutTypeHeartbeat, heartbeatFrom.Add(a.Options.HeartbeatTimeout))
		}
		if a.Options.StartToCloseTimeout > 0 {
			consider(TimeoutTypeStartToClose, a.StartedAt.Add(a.Options.StartToCloseTimeout))
		}
	}
	if selected == "" {
		return "", false
	}
	return selected, true
}

func (a *ActivityExecution) applyTimeoutLocked(now time.Time, timeout TimeoutType) error {
	a.LastTimeout = timeout
	timeoutErr := &ActivityTimeoutError{
		TimeoutType: timeout,
		ActivityID:  a.ID,
		Attempt:     a.Attempt,
	}
	if timeout == TimeoutTypeScheduleToClose {
		a.State = ActivityStateTimedOut
		a.LastError = timeoutErr
		a.closeCancellationLocked()
		return timeoutErr
	}
	a.handleFailureLocked(now, timeoutErr, timeout)
	return timeoutErr
}

func (a *ActivityExecution) handleFailureLocked(now time.Time, err error, timeout TimeoutType) {
	a.LastError = err
	if timeout != "" {
		a.LastTimeout = timeout
	}
	if !a.Options.RetryPolicy.ShouldRetry(a.Attempt, err) {
		if timeout != "" {
			a.State = ActivityStateTimedOut
		} else {
			a.State = ActivityStateFailed
		}
		a.closeCancellationLocked()
		return
	}
	delay := a.Options.RetryPolicy.NextBackoff(a.Attempt)
	a.State = ActivityStateScheduled
	a.Attempt++
	a.NextRetryAt = now.Add(delay)
	a.AttemptScheduledAt = a.NextRetryAt
	a.StartedAt = time.Time{}
	a.LastHeartbeatAt = time.Time{}
}

func (a *ActivityExecution) closeCancellationLocked() {
	if a.cancellation == nil {
		return
	}
	a.cancellation.close()
}

func (a *ActivityExecution) isTerminalLocked() bool {
	switch a.State {
	case ActivityStateCompleted,
		ActivityStateFailed,
		ActivityStateTimedOut,
		ActivityStateCanceled,
		ActivityStateAbandoned:
		return true
	default:
		return false
	}
}

func (a *ActivityExecution) IsTerminal() bool {
	if a == nil {
		return true
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.isTerminalLocked()
}

func (a *ActivityExecution) RequestCancel(cancellationType CancellationType) {
	if a == nil {
		return
	}
	cancellationType = defaultCancellationType(cancellationType)
	a.mu.Lock()
	if a.isTerminalLocked() {
		a.mu.Unlock()
		return
	}
	a.CancellationType = cancellationType
	if cancellationType == CancellationTypeAbandon {
		a.State = ActivityStateAbandoned
		a.mu.Unlock()
		a.cancellation.Request(cancellationType)
		a.closeCancellationLocked()
		return
	}
	a.State = ActivityStateCanceling
	a.mu.Unlock()
	a.cancellation.Request(cancellationType)
}

func (a *ActivityExecution) ConfirmCanceled() {
	if a == nil {
		return
	}
	a.mu.Lock()
	if a.isTerminalLocked() {
		a.mu.Unlock()
		return
	}
	a.State = ActivityStateCanceled
	a.mu.Unlock()
	a.cancellation.ConfirmCanceled()
}

func (a *ActivityExecution) WaitForCancellation(contexts ...context.Context) error {
	if a == nil {
		return nil
	}
	return a.cancellation.Wait(contexts...)
}

func (a *ActivityExecution) Cancellation() *CancellationState {
	if a == nil {
		return nil
	}
	return a.cancellation
}

func (a *ActivityExecution) Done() <-chan struct{} {
	if a == nil {
		ch := make(chan struct{})
		close(ch)
		return ch
	}
	return a.cancellation.Done()
}

func (a *ActivityExecution) GetHeartbeatDetails() []byte {
	if a == nil {
		return nil
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	return cloneBytes(a.HeartbeatDetails)
}

func (a *ActivityExecution) LastHeartbeatDetails() []byte {
	return a.GetHeartbeatDetails()
}

func (a *ActivityExecution) RetryAttempt() int {
	if a == nil {
		return 0
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.Attempt
}

func (a *ActivityExecution) StateValue() ActivityState {
	if a == nil {
		return ""
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.State
}

func (a *ActivityExecution) RetryDelay(attempt int) time.Duration {
	if a == nil {
		return 0
	}
	return a.Options.RetryPolicy.NextBackoff(attempt)
}
