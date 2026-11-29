package workflow

import (
	"context"
	"errors"
	"strings"
	"testing"
	"time"
)

func acceptanceHistory(t *testing.T, events ...Event) *History {
	t.Helper()
	history := NewHistory()
	for _, event := range events {
		if err := history.Append(event); err != nil {
			t.Fatalf("append event: %v", err)
		}
	}
	return history
}

func TestReplayDetectsReorderedCommands(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeWorkflowExecutionStarted},
		Event{Type: EventTypeActivityTaskScheduled, ActivityID: "charge", ActivityType: "Charge"},
		Event{Type: EventTypeTimerStarted, TimerID: "wait"},
	)
	replayer := NewReplayer(history)
	err := replayer.StartTimer("wait", time.Minute)
	if !errors.Is(err, ErrNonDeterministicWorkflow) {
		t.Fatalf("expected non-determinism, got %v", err)
	}
	var nonDeterministic *NonDeterministicError
	if !errors.As(err, &nonDeterministic) {
		t.Fatalf("expected detailed error, got %T", err)
	}
	if !strings.Contains(nonDeterministic.Detail, "ActivityTaskScheduled") {
		t.Fatalf("error does not identify actual event: %v", err)
	}
}

func TestReplayDetectsMissingAndExtraCommands(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeWorkflowExecutionStarted},
		Event{Type: EventTypeActivityTaskScheduled, ActivityID: "a", ActivityType: "A"},
		Event{Type: EventTypeTimerStarted, TimerID: "t"},
	)
	if err := ReplayCommands(history, []Command{
		{Type: CommandTypeScheduleActivity, ActivityID: "a", ActivityType: "A"},
	}); !errors.Is(err, ErrNonDeterministicWorkflow) {
		t.Fatalf("missing command must fail, got %v", err)
	}

	history = acceptanceHistory(t,
		Event{Type: EventTypeWorkflowExecutionStarted},
		Event{Type: EventTypeActivityTaskScheduled, ActivityID: "a", ActivityType: "A"},
	)
	if err := ReplayCommands(history, []Command{
		{Type: CommandTypeScheduleActivity, ActivityID: "a", ActivityType: "A"},
		{Type: CommandTypeStartTimer, TimerID: "t"},
	}); !errors.Is(err, ErrNonDeterministicWorkflow) {
		t.Fatalf("extra command must fail, got %v", err)
	}
}

func TestReplayDetectsIdentifierMismatch(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeActivityTaskScheduled, ActivityID: "a", ActivityType: "A"},
	)
	err := NewReplayer(history).ScheduleActivity("B", "a")
	if !errors.Is(err, ErrNonDeterministicWorkflow) {
		t.Fatalf("activity type mismatch must fail, got %v", err)
	}
}

func TestGetVersionRecordsOnceAndCaches(t *testing.T) {
	replayer := NewRecorder()
	first, err := replayer.GetVersion("new-charge-path", 1, 2)
	if err != nil {
		t.Fatal(err)
	}
	second, err := replayer.GetVersion("new-charge-path", 1, 2)
	if err != nil {
		t.Fatal(err)
	}
	if first != 2 || second != 2 {
		t.Fatalf("expected version 2 twice, got %d and %d", first, second)
	}
	events := replayer.Events()
	if len(events) != 1 || events[0].Type != EventTypeMarkerRecorded {
		t.Fatalf("expected exactly one marker, got %#v", events)
	}
	if events[0].ChangeID != "new-charge-path" || events[0].Version != 2 {
		t.Fatalf("unexpected marker: %#v", events[0])
	}
}

func TestGetVersionReplaysMarker(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeWorkflowExecutionStarted},
		Event{Type: EventTypeMarkerRecorded, ChangeID: "new-charge-path", Version: 2},
		Event{Type: EventTypeWorkflowExecutionCompleted},
	)
	var observed int
	err := historyReplay(t, history, func(ctx *WorkflowContext) error {
		version, err := ctx.GetVersion("new-charge-path", 1, 2)
		if err != nil {
			return err
		}
		observed = version
		return ctx.CompleteWorkflow()
	})
	if err != nil {
		t.Fatal(err)
	}
	if observed != 2 {
		t.Fatalf("expected replayed version 2, got %d", observed)
	}
}

func TestGetVersionOldHistoryFallsBackWithoutMarker(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeWorkflowExecutionStarted},
		Event{Type: EventTypeActivityTaskScheduled, ActivityID: "a", ActivityType: "A"},
		Event{Type: EventTypeWorkflowExecutionCompleted},
	)
	replayer := NewReplayer(history)
	version, err := replayer.GetVersion("new-charge-path", 1, 2)
	if err != nil {
		t.Fatal(err)
	}
	if version != DefaultVersion {
		t.Fatalf("expected DefaultVersion, got %d", version)
	}
	if err := replayer.ScheduleActivity("A", "a"); err != nil {
		t.Fatalf("subsequent old-history command should match: %v", err)
	}
	if err := replayer.CompleteWorkflow(); err != nil {
		t.Fatal(err)
	}
	if got := len(replayer.Events()); got != 3 {
		t.Fatalf("old history must not gain a marker, got %d events", got)
	}
}

func TestGetVersionRejectsUnsupportedRecordedVersion(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeMarkerRecorded, ChangeID: "change", Version: 7},
	)
	_, err := NewReplayer(history).GetVersion("change", 1, 3)
	if !errors.Is(err, ErrIncompatibleVersion) {
		t.Fatalf("expected incompatible version, got %v", err)
	}
}

func TestGetVersionMissingMarkerDoesNotConsumeAnotherMarker(t *testing.T) {
	history := acceptanceHistory(t,
		Event{Type: EventTypeMarkerRecorded, ChangeID: "other-change", Version: 2},
		Event{Type: EventTypeWorkflowExecutionCompleted},
	)
	var first, second int
	err := historyReplay(t, history, func(ctx *WorkflowContext) error {
		var err error
		first, err = ctx.GetVersion("absent-change", 1, 2)
		if err != nil {
			return err
		}
		second, err = ctx.GetVersion("other-change", 1, 2)
		if err != nil {
			return err
		}
		return ctx.CompleteWorkflow()
	})
	if err != nil {
		t.Fatal(err)
	}
	if first != DefaultVersion || second != 2 {
		t.Fatalf("expected default then recorded version, got %d and %d", first, second)
	}
}

func historyReplay(t *testing.T, history *History, workflow WorkflowFunc) error {
	t.Helper()
	return NewReplayer(history).Run(workflow)
}

func TestHeartbeatTimeoutRetriesAndInheritsDetails(t *testing.T) {
	t0 := time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)
	activity := NewActivityExecutionAt(ActivityOptions{
		ActivityID:             "charge",
		ActivityType:           "Charge",
		StartToCloseTimeout:    time.Hour,
		ScheduleToCloseTimeout: 4 * time.Hour,
		HeartbeatTimeout:       10 * time.Second,
		RetryPolicy: RetryPolicy{
			InitialInterval:    5 * time.Second,
			BackoffCoefficient: 2,
			MaxAttempts:        3,
		},
	}, t0)
	if err := activity.Start(t0); err != nil {
		t.Fatal(err)
	}
	if err := activity.HeartbeatAt(t0.Add(3*time.Second), []byte("processed:42")); err != nil {
		t.Fatal(err)
	}
	timeout, fired := activity.CheckTimeout(t0.Add(13 * time.Second))
	if !fired || timeout != TimeoutTypeHeartbeat {
		t.Fatalf("expected heartbeat timeout, got %q fired=%v", timeout, fired)
	}
	if activity.State != ActivityStateScheduled {
		t.Fatalf("expected scheduled retry, got %s", activity.State)
	}
	if activity.Attempt != 2 {
		t.Fatalf("expected attempt 2, got %d", activity.Attempt)
	}
	if got := string(activity.GetHeartbeatDetails()); got != "processed:42" {
		t.Fatalf("heartbeat details were not inherited: %q", got)
	}
	wantRetry := t0.Add(13*time.Second + 5*time.Second)
	if !activity.NextRetryAt.Equal(wantRetry) {
		t.Fatalf("expected retry at %v, got %v", wantRetry, activity.NextRetryAt)
	}
	if err := activity.Start(activity.NextRetryAt); err != nil {
		t.Fatal(err)
	}
	if got := string(activity.GetHeartbeatDetails()); got != "processed:42" {
		t.Fatalf("details missing after retry start: %q", got)
	}
}

func TestNonRetryableFailureStopsImmediately(t *testing.T) {
	t0 := time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)
	activity := NewActivityExecutionAt(ActivityOptions{
		ActivityID:   "charge",
		ActivityType: "Charge",
		RetryPolicy: RetryPolicy{
			InitialInterval:    time.Second,
			BackoffCoefficient: 2,
			MaxAttempts:        5,
		},
	}, t0)
	if err := activity.Start(t0); err != nil {
		t.Fatal(err)
	}
	err := NewNonRetryableError(errors.New("card stolen"))
	if err := activity.FailAt(t0.Add(time.Second), err); err != nil {
		t.Fatal(err)
	}
	if activity.State != ActivityStateFailed {
		t.Fatalf("expected failed terminal state, got %s", activity.State)
	}
	if activity.Attempt != 1 {
		t.Fatalf("non-retryable failure must not schedule another attempt, got %d", activity.Attempt)
	}
}

func TestActivityTimeoutDimensions(t *testing.T) {
	t0 := time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)

	scheduleToStart := NewActivityExecutionAt(ActivityOptions{
		ActivityID:             "a",
		ActivityType:           "A",
		ScheduleToStartTimeout: 5 * time.Second,
	}, t0)
	timeout, fired := scheduleToStart.CheckTimeout(t0.Add(5 * time.Second))
	if !fired || timeout != TimeoutTypeScheduleToStart {
		t.Fatalf("expected schedule-to-start, got %q fired=%v", timeout, fired)
	}
	if !errors.Is(scheduleToStart.LastError, ErrScheduleToStartTimeout) {
		t.Fatalf("unexpected timeout error: %v", scheduleToStart.LastError)
	}

	startToClose := NewActivityExecutionAt(ActivityOptions{
		ActivityID:          "a",
		ActivityType:        "A",
		StartToCloseTimeout: 5 * time.Second,
	}, t0)
	if err := startToClose.Start(t0); err != nil {
		t.Fatal(err)
	}
	timeout, fired = startToClose.CheckTimeout(t0.Add(5 * time.Second))
	if !fired || timeout != TimeoutTypeStartToClose {
		t.Fatalf("expected start-to-close, got %q fired=%v", timeout, fired)
	}

	scheduleToClose := NewActivityExecutionAt(ActivityOptions{
		ActivityID:             "a",
		ActivityType:           "A",
		StartToCloseTimeout:    time.Hour,
		ScheduleToCloseTimeout: 30 * time.Second,
	}, t0)
	if err := scheduleToClose.Start(t0); err != nil {
		t.Fatal(err)
	}
	timeout, fired = scheduleToClose.CheckTimeout(t0.Add(30 * time.Second))
	if !fired || timeout != TimeoutTypeScheduleToClose {
		t.Fatalf("expected schedule-to-close, got %q fired=%v", timeout, fired)
	}
}

func TestRetryPolicyMatchesNonRetryableErrorType(t *testing.T) {
	policy := RetryPolicy{
		InitialInterval:    time.Second,
		MaxAttempts:        3,
		NonRetryableErrors: []string{"ValidationError"},
	}
	if policy.ShouldRetry(1, &acceptanceTypedError{typeName: "ValidationError"}) {
		t.Fatal("configured failure type must not retry")
	}
}

type acceptanceTypedError struct {
	typeName string
}

func (e *acceptanceTypedError) Error() string { return e.typeName }
func (e *acceptanceTypedError) Type() string  { return e.typeName }

func TestDisconnectedContextAllowsCompensationAfterCancel(t *testing.T) {
	replayer := NewRecorder()
	ctx := NewWorkflowContext(replayer)
	ctx.Cancel()
	if err := ctx.ScheduleActivity("Charge", "charge"); !errors.Is(err, ErrWorkflowCanceled) {
		t.Fatalf("canceled context must reject new work, got %v", err)
	}
	cleanup := ctx.DisconnectedContext()
	if err := cleanup.ScheduleActivity("RollbackCharge", "rollback"); err != nil {
		t.Fatalf("disconnected compensation must execute: %v", err)
	}
	events := replayer.Events()
	if len(events) != 1 || events[0].ActivityType != "RollbackCharge" {
		t.Fatalf("unexpected recorded events: %#v", events)
	}
}

func TestWaitCancellationBlocksUntilConfirmed(t *testing.T) {
	t0 := time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)
	ctx := NewWorkflowContext(NewRecorder())
	activity, err := ctx.StartActivity(ActivityOptions{
		ActivityID:       "charge",
		ActivityType:     "Charge",
		CancellationType: CancellationTypeWaitCancellationCompleted,
	})
	if err != nil {
		t.Fatal(err)
	}
	activity.StartedAt = t0
	activity.State = ActivityStateRunning
	ctx.RequestCancel()
	if activity.State != ActivityStateCanceling {
		t.Fatalf("expected canceling activity, got %s", activity.State)
	}
	done := make(chan error, 1)
	go func() {
		waitCtx, cancel := context.WithTimeout(context.Background(), time.Second)
		defer cancel()
		done <- ctx.WaitForCancellation(waitCtx)
	}()
	select {
	case err := <-done:
		t.Fatalf("cleanup returned before terminal confirmation: %v", err)
	case <-time.After(20 * time.Millisecond):
	}
	activity.ConfirmCanceled()
	select {
	case err := <-done:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(time.Second):
		t.Fatal("cleanup did not unblock after cancellation confirmation")
	}
}

func TestTryCancelAndAbandonDoNotBlockCleanup(t *testing.T) {
	t0 := time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)
	for _, test := range []struct {
		name             string
		cancellationType CancellationType
		wantState        ActivityState
	}{
		{"try", CancellationTypeTryCancel, ActivityStateCanceling},
		{"abandon", CancellationTypeAbandon, ActivityStateAbandoned},
	} {
		t.Run(test.name, func(t *testing.T) {
			ctx := NewWorkflowContext(NewRecorder())
			activity, err := ctx.StartActivity(ActivityOptions{
				ActivityID:       "charge",
				ActivityType:     "Charge",
				CancellationType: test.cancellationType,
			})
			if err != nil {
				t.Fatal(err)
			}
			if err := activity.Start(t0); err != nil {
				t.Fatal(err)
			}
			ctx.RequestCancel()
			if activity.State != test.wantState {
				t.Fatalf("expected %s, got %s", test.wantState, activity.State)
			}
			waitCtx, cancel := context.WithTimeout(context.Background(), 20*time.Millisecond)
			defer cancel()
			if err := ctx.WaitForCancellation(waitCtx); err != nil {
				t.Fatalf("cleanup should not block for %s: %v", test.cancellationType, err)
			}
		})
	}
}

func TestHistoryIsAppendOnlyAndReturnsCopies(t *testing.T) {
	history := NewHistory()
	payload := []byte("one")
	if err := history.Append(Event{Type: EventTypeMarkerRecorded, Details: payload}); err != nil {
		t.Fatal(err)
	}
	payload[0] = 'X'
	events := history.Events()
	events[0].Details[0] = 'Y'
	again := history.Events()
	if string(again[0].Details) != "one" {
		t.Fatalf("history was mutated through a returned slice: %q", again[0].Details)
	}
	if err := history.Append(Event{ID: 1, Type: EventTypeTimerStarted}); !errors.Is(err, ErrNonMonotonicEvent) {
		t.Fatalf("duplicate event id must fail, got %v", err)
	}
}
