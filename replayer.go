package workflow

import (
	"errors"
	"fmt"
)

const (
	// DefaultVersion is returned for a patch gate absent from an old history.
	DefaultVersion = -1
)

// Replayer validates commands against history or records commands for a new
// execution.
type Replayer struct {
	history []Event
	cursor  int

	recording bool
	commands  []Command
	commandNo int

	versions      map[string]int
	versionMarked map[string]struct{}
	terminal      bool
	lastError     error
	fatal         error

	cancelSeen        bool
	onCancelRequested func()
}

// WorkflowFunc is replayed by Run.
type WorkflowFunc func(*WorkflowContext) error

// NewReplayer creates a replaying replayer. A nil history creates a recording
// replayer.
func NewReplayer(history interface{}) *Replayer {
	switch value := history.(type) {
	case nil:
		return NewRecorder()
	case *History:
		if value == nil {
			return NewRecorder()
		}
		return newReplayReplayer(value.Events())
	case History:
		return newReplayReplayer(value.Events())
	case []Event:
		return newReplayReplayer(value)
	default:
		panic(fmt.Sprintf("workflow: unsupported history type %T", history))
	}
}

func newReplayReplayer(events []Event) *Replayer {
	r := &Replayer{
		history:       cloneEvents(events),
		versions:      make(map[string]int),
		versionMarked: make(map[string]struct{}),
	}
	return r
}

// NewRecorder starts a fresh execution and appends newly emitted events.
func NewRecorder(initial ...Event) *Replayer {
	r := &Replayer{
		history:       cloneEvents(initial),
		recording:     true,
		versions:      make(map[string]int),
		versionMarked: make(map[string]struct{}),
	}
	return r
}

func NewRecordingReplayer(initial ...Event) *Replayer {
	return NewRecorder(initial...)
}

func NewReplayReplayer(events []Event) *Replayer {
	return newReplayReplayer(events)
}

func NewWorkflowReplayer(history *History) *Replayer {
	return NewReplayer(history)
}

func cloneEvents(events []Event) []Event {
	out := make([]Event, len(events))
	for i := range events {
		out[i] = events[i].Clone()
	}
	return out
}

// Run replays workflow code. It verifies that every command emitted by the
// code matches the next decision event and that no recorded decision is left
// unconsumed.
func (r *Replayer) Run(workflow WorkflowFunc) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	if workflow == nil {
		return fmt.Errorf("workflow: nil workflow function")
	}
	ctx := NewWorkflowContext(r)
	err := workflow(ctx)
	if err != nil {
		r.lastError = err
		if errors.Is(err, ErrNonDeterministicWorkflow) {
			r.fatal = err
		}
		return err
	}
	if r.fatal != nil {
		return r.fatal
	}
	if err := r.Finalize(); err != nil {
		r.lastError = err
		return err
	}
	return nil
}

func (r *Replayer) Replay(workflow WorkflowFunc) error {
	return r.Run(workflow)
}

// ScheduleActivity emits and validates an ActivityTaskScheduled command.
func (r *Replayer) ScheduleActivity(args ...interface{}) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	opts, err := parseActivityArgs(args, r.commandNo+1)
	if err != nil {
		return err
	}
	return r.emit(Command{
		Type:         CommandTypeScheduleActivity,
		ActivityID:   opts.activityID(),
		ActivityType: opts.activityType(),
	})
}

func (r *Replayer) ScheduleActivityWithOptions(opts ActivityOptions) error {
	return r.ScheduleActivity(opts)
}

func (r *Replayer) ScheduleActivityWithID(activityType, activityID string) error {
	return r.ScheduleActivity(activityType, activityID)
}

// StartTimer emits and validates a durable timer command.
func (r *Replayer) StartTimer(args ...interface{}) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	opts, err := parseTimerArgs(args, r.commandNo+1)
	if err != nil {
		return err
	}
	return r.emit(Command{
		Type:     CommandTypeStartTimer,
		TimerID:  opts.timerID(),
		Duration: opts.Duration,
	})
}

func (r *Replayer) StartTimerWithOptions(opts TimerOptions) error {
	return r.StartTimer(opts)
}

// StartChildWorkflow emits and validates a child workflow command.
func (r *Replayer) StartChildWorkflow(args ...interface{}) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	opts, err := parseChildArgs(args)
	if err != nil {
		return err
	}
	return r.emit(Command{
		Type:              CommandTypeStartChildWorkflow,
		ChildWorkflowID:   opts.workflowID(),
		ChildWorkflowType: opts.workflowType(),
		CancellationType:  opts.CancellationType,
	})
}

func (r *Replayer) StartChildWorkflowWithOptions(opts ChildWorkflowOptions) error {
	return r.StartChildWorkflow(opts)
}

// RequestCancelActivity emits and validates an activity cancellation request.
func (r *Replayer) RequestCancelActivity(activityID interface{}) error {
	id, err := identifierArg(activityID)
	if err != nil {
		return err
	}
	return r.emit(Command{Type: CommandTypeRequestCancelActivity, ActivityID: id})
}

// SignalExternal emits and validates an external signal command.
func (r *Replayer) SignalExternal(args ...interface{}) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	opts, err := parseSignalArgs(args)
	if err != nil {
		return err
	}
	return r.emit(Command{
		Type:             CommandTypeSignalExternal,
		SignalName:       opts.signalName(),
		TargetWorkflowID: opts.targetWorkflowID(),
		TargetRunID:      opts.TargetRunID,
		Payload:          cloneBytes(opts.Payload),
	})
}

func (r *Replayer) SignalExternalWithOptions(opts SignalOptions) error {
	return r.SignalExternal(opts)
}

// CompleteWorkflow emits and validates the workflow terminal event. With no
// arguments it completes successfully; a string or []byte is the result.
func (r *Replayer) CompleteWorkflow(args ...interface{}) error {
	opts := CompleteWorkflowOptions{Outcome: EventTypeWorkflowExecutionCompleted}
	switch len(args) {
	case 0:
	case 1:
		if args[0] == nil {
			break
		}
		switch value := args[0].(type) {
		case CompleteWorkflowOptions:
			opts = value
		case *CompleteWorkflowOptions:
			if value == nil {
				return fmt.Errorf("workflow: nil completion options")
			}
			opts = *value
		case []byte:
			opts.Result = cloneBytes(value)
		case string:
			opts.Result = []byte(value)
		case EventType:
			opts.Outcome = value
		case Command:
			if value.Outcome != "" {
				opts.Outcome = value.Outcome
			}
			opts.Result = cloneBytes(value.Result)
		case *Command:
			if value == nil {
				return fmt.Errorf("workflow: nil command")
			}
			if value.Outcome != "" {
				opts.Outcome = value.Outcome
			}
			opts.Result = cloneBytes(value.Result)
		default:
			return fmt.Errorf("workflow: unsupported CompleteWorkflow argument %T", value)
		}
	default:
		return fmt.Errorf("workflow: CompleteWorkflow accepts one optional result")
	}
	if opts.Outcome == "" {
		opts.Outcome = EventTypeWorkflowExecutionCompleted
	}
	switch opts.Outcome {
	case EventTypeWorkflowExecutionCompleted,
		EventTypeWorkflowExecutionFailed,
		EventTypeWorkflowExecutionCanceled:
	default:
		return fmt.Errorf("workflow: invalid workflow completion outcome %q", opts.Outcome)
	}
	return r.emit(Command{
		Type:    CommandTypeCompleteWorkflow,
		Outcome: opts.Outcome,
		Result:  cloneBytes(opts.Result),
	})
}

func (r *Replayer) CompleteWorkflowWithOptions(opts CompleteWorkflowOptions) error {
	return r.CompleteWorkflow(opts)
}

func identifierArg(value interface{}) (string, error) {
	switch typed := value.(type) {
	case string:
		return typed, nil
	case Command:
		return typed.ActivityID, nil
	case *Command:
		if typed == nil {
			return "", fmt.Errorf("workflow: nil command")
		}
		return typed.ActivityID, nil
	case ActivityOptions:
		return typed.activityID(), nil
	case ActivityExecution:
		return typed.ID, nil
	case *ActivityExecution:
		if typed == nil {
			return "", fmt.Errorf("workflow: nil activity")
		}
		return typed.ID, nil
	default:
		return "", fmt.Errorf("workflow: unsupported activity identifier %T", value)
	}
}

func (r *Replayer) emit(cmd Command) error {
	if r.fatal != nil {
		return r.fatal
	}
	if r.terminal {
		return fmt.Errorf("%w: %w: command emitted after CompleteWorkflow", ErrNonDeterministicWorkflow, ErrTerminalWorkflow)
	}
	if cmd.kind() == "" {
		return fmt.Errorf("%w: empty command type", ErrInvalidState)
	}
	if r.recording {
		event, err := eventFromCommand(cmd)
		if err != nil {
			return err
		}
		if err := r.appendEvent(event); err != nil {
			return err
		}
		r.commands = append(r.commands, cmd)
		r.commandNo++
		if cmd.kind() == CommandTypeCompleteWorkflow {
			r.terminal = true
		}
		return nil
	}

	index, event, ok := r.nextDecision()
	if !ok {
		err := &NonDeterministicError{
			HistoryIndex: len(r.history),
			CommandIndex: r.commandNo,
			Expected:     cmd.kind(),
			Detail:       "history has no corresponding decision event",
		}
		r.lastError = err
		r.fatal = err
		return err
	}
	if err := matchCommand(cmd, event); err != nil {
		err.HistoryIndex = index
		err.CommandIndex = r.commandNo
		r.lastError = err
		r.fatal = err
		return err
	}
	r.cursor = index + 1
	r.commands = append(r.commands, cmd)
	r.commandNo++
	if cmd.kind() == CommandTypeCompleteWorkflow {
		r.terminal = true
	}
	return nil
}

func eventFromCommand(cmd Command) (Event, error) {
	event := Event{Type: commandEventType(cmd)}
	if event.Type == "" {
		return Event{}, fmt.Errorf("%w: unsupported command %q", ErrInvalidState, cmd.kind())
	}
	event.ActivityID = cmd.ActivityID
	event.ActivityType = cmd.ActivityType
	event.TimerID = cmd.TimerID
	event.Duration = cmd.Duration
	event.ChildWorkflowID = cmd.ChildWorkflowID
	event.ChildWorkflowType = cmd.ChildWorkflowType
	event.CancellationType = cmd.CancellationType
	event.SignalName = cmd.SignalName
	event.TargetWorkflowID = cmd.TargetWorkflowID
	event.TargetRunID = cmd.TargetRunID
	event.Payload = cloneBytes(cmd.Payload)
	event.ChangeID = cmd.ChangeID
	event.MarkerName = cmd.markerID()
	event.Version = cmd.Version
	event.Result = cloneBytes(cmd.Result)
	return event, nil
}

func commandEventType(cmd Command) EventType {
	switch cmd.kind() {
	case CommandTypeScheduleActivity:
		return EventTypeActivityTaskScheduled
	case CommandTypeStartTimer:
		return EventTypeTimerStarted
	case CommandTypeStartChildWorkflow:
		return EventTypeStartChildWorkflowExecutionInitiated
	case CommandTypeRequestCancelActivity:
		return EventTypeActivityTaskCancelRequested
	case CommandTypeSignalExternal:
		return EventTypeSignalExternalWorkflowExecutionInitiated
	case CommandTypeCompleteWorkflow:
		if cmd.Outcome != "" {
			return cmd.Outcome
		}
		return EventTypeWorkflowExecutionCompleted
	case CommandTypeRecordMarker:
		return EventTypeMarkerRecorded
	case CommandTypeRequestCancelChildWorkflow:
		return EventTypeChildWorkflowExecutionCanceled
	}
	return ""
}

func matchCommand(cmd Command, event Event) *NonDeterministicError {
	expected := commandEventType(cmd)
	if event.Type != expected {
		return &NonDeterministicError{
			Expected: cmd.kind(),
			Actual:   event.Type,
			Detail:   fmt.Sprintf("recorded event type %s does not match command event %s", event.Type, expected),
		}
	}
	switch cmd.kind() {
	case CommandTypeScheduleActivity:
		if event.activityTypeValue() != "" && cmd.activityTypeValue() != event.activityTypeValue() {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail: fmt.Sprintf("activity type %q does not match recorded type %q",
					cmd.activityTypeValue(), event.activityTypeValue()),
			}
		}
		if event.ActivityID != "" && cmd.ActivityID != event.ActivityID {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail:   fmt.Sprintf("activity id %q does not match recorded id %q", cmd.ActivityID, event.ActivityID),
			}
		}
	case CommandTypeStartTimer:
		if event.timerIDValue() != "" && cmd.TimerID != event.timerIDValue() {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail: fmt.Sprintf("timer id %q does not match recorded id %q",
					cmd.TimerID, event.timerIDValue()),
			}
		}
	case CommandTypeStartChildWorkflow:
		typeMismatch := event.childTypeValue() != "" && cmd.childTypeValue() != event.childTypeValue()
		idMismatch := event.ChildWorkflowID != "" && cmd.ChildWorkflowID != event.ChildWorkflowID
		if typeMismatch || idMismatch {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail: fmt.Sprintf("child workflow (%q,%q) does not match recorded (%q,%q)",
					cmd.childTypeValue(), cmd.ChildWorkflowID, event.childTypeValue(), event.ChildWorkflowID),
			}
		}
	case CommandTypeRequestCancelActivity:
		if event.ActivityID != "" && cmd.ActivityID != event.ActivityID {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail:   fmt.Sprintf("cancel activity id %q does not match recorded id %q", cmd.ActivityID, event.ActivityID),
			}
		}
	case CommandTypeSignalExternal:
		nameMismatch := event.signalNameValue() != "" && cmd.SignalName != event.signalNameValue()
		targetMismatch := event.signalTargetValue() != "" && cmd.TargetWorkflowID != event.signalTargetValue()
		if nameMismatch || targetMismatch {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail: fmt.Sprintf("signal (%q,%q) does not match recorded (%q,%q)",
					cmd.TargetWorkflowID, cmd.SignalName, event.signalTargetValue(), event.signalNameValue()),
			}
		}
	case CommandTypeRecordMarker:
		if event.markerID() != "" && cmd.markerID() != event.markerID() {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail: fmt.Sprintf("marker change id %q does not match recorded id %q",
					cmd.markerID(), event.markerID()),
			}
		}
	case CommandTypeCompleteWorkflow:
		if cmd.Outcome != "" && event.Type != cmd.Outcome {
			return &NonDeterministicError{
				Expected: cmd.kind(),
				Actual:   event.Type,
				Detail:   fmt.Sprintf("completion outcome %s does not match recorded %s", cmd.Outcome, event.Type),
			}
		}
	}
	return nil
}

func isDecisionEvent(eventType EventType) bool {
	switch eventType {
	case EventTypeActivityTaskScheduled,
		EventTypeTimerStarted,
		EventTypeStartChildWorkflowExecutionInitiated,
		EventTypeActivityTaskCancelRequested,
		EventTypeSignalExternalWorkflowExecutionInitiated,
		EventTypeWorkflowExecutionCompleted,
		EventTypeWorkflowExecutionFailed,
		EventTypeWorkflowExecutionCanceled,
		EventTypeMarkerRecorded:
		return true
	default:
		return false
	}
}

func (r *Replayer) nextDecision() (int, Event, bool) {
	for index := r.cursor; index < len(r.history); index++ {
		if r.history[index].Type == EventTypeWorkflowExecutionCancelRequested && !r.cancelSeen {
			r.cancelSeen = true
			if r.onCancelRequested != nil {
				r.onCancelRequested()
			}
		}
		if isDecisionEvent(r.history[index].Type) {
			return index, r.history[index], true
		}
	}
	return -1, Event{}, false
}

// Finalize verifies that workflow code emitted all recorded decisions.
func (r *Replayer) Finalize() error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	if r.recording {
		return nil
	}
	if r.fatal != nil {
		return r.fatal
	}
	if index, event, ok := r.nextDecision(); ok {
		err := &NonDeterministicError{
			HistoryIndex: index,
			CommandIndex: r.commandNo,
			Actual:       event.Type,
			Detail:       "workflow did not emit a command for the recorded decision",
		}
		r.lastError = err
		r.fatal = err
		return err
	}
	return nil
}

// ReplayCommands validates a complete command stream against the history.
func (r *Replayer) ReplayCommands(commands ...Command) error {
	if r == nil {
		return fmt.Errorf("workflow: nil replayer")
	}
	for _, cmd := range commands {
		if err := r.emit(cmd); err != nil {
			return err
		}
	}
	return r.Finalize()
}

func (r *Replayer) ValidateCommands(commands []Command) error {
	return r.ReplayCommands(commands...)
}

// GetVersion implements the patch-gate semantics.
//
// New executions record MarkerRecorded(changeID, maxSupported). Replays consume
// a matching marker and validate its range. When no marker exists at the
// current decision position, the history is treated as pre-patch: no marker is
// written and DefaultVersion is returned.
func (r *Replayer) GetVersion(changeID string, minSupported, maxSupported int) (int, error) {
	if r == nil {
		return 0, fmt.Errorf("workflow: nil replayer")
	}
	if r.fatal != nil {
		return 0, r.fatal
	}
	if minSupported > maxSupported {
		err := &VersionError{
			ChangeID:     changeID,
			Version:      maxSupported,
			MinSupported: minSupported,
			MaxSupported: maxSupported,
		}
		r.lastError = err
		r.fatal = err
		return 0, err
	}
	if version, ok := r.versions[changeID]; ok {
		if version != DefaultVersion && (version < minSupported || version > maxSupported) {
			err := &VersionError{
				ChangeID:     changeID,
				Version:      version,
				MinSupported: minSupported,
				MaxSupported: maxSupported,
			}
			r.lastError = err
			r.fatal = err
			return 0, err
		}
		return version, nil
	}
	if r.recording {
		event := Event{
			Type:       EventTypeMarkerRecorded,
			ChangeID:   changeID,
			MarkerName: changeID,
			Version:    maxSupported,
		}
		if err := r.appendEvent(event); err != nil {
			return 0, err
		}
		r.commands = append(r.commands, Command{
			Type:     CommandTypeRecordMarker,
			ChangeID: changeID,
			Version:  maxSupported,
		})
		r.commandNo++
		r.versions[changeID] = maxSupported
		r.versionMarked[changeID] = struct{}{}
		return maxSupported, nil
	}

	index, event, ok := r.nextDecision()
	if ok && event.Type == EventTypeMarkerRecorded && event.markerID() == changeID {
		if event.Version < minSupported || event.Version > maxSupported {
			err := &VersionError{
				ChangeID:     changeID,
				Version:      event.Version,
				MinSupported: minSupported,
				MaxSupported: maxSupported,
			}
			r.lastError = err
			r.fatal = err
			return 0, err
		}
		r.cursor = index + 1
		r.versions[changeID] = event.Version
		r.versionMarked[changeID] = struct{}{}
		r.commands = append(r.commands, Command{
			Type:     CommandTypeRecordMarker,
			ChangeID: changeID,
			Version:  event.Version,
		})
		r.commandNo++
		return event.Version, nil
	}
	r.versions[changeID] = DefaultVersion
	return DefaultVersion, nil
}

func (r *Replayer) appendEvent(event Event) error {
	nextID := int64(1)
	if len(r.history) > 0 {
		nextID = r.history[len(r.history)-1].id() + 1
	}
	if event.id() == 0 {
		event.ID = nextID
		event.EventID = nextID
	}
	r.history = append(r.history, event.Clone())
	return nil
}

func (r *Replayer) commandCount() int {
	return r.commandNo
}

func (r *Replayer) LastError() error {
	if r == nil {
		return nil
	}
	return r.lastError
}

func (r *Replayer) Err() error {
	return r.LastError()
}

// History returns a snapshot of all replayed or recorded events.
func (r *Replayer) History() *History {
	if r == nil {
		return NewHistory()
	}
	return NewHistory(r.history...)
}

func (r *Replayer) Events() []Event {
	if r == nil {
		return nil
	}
	return cloneEvents(r.history)
}

func (r *Replayer) RecordedEvents() []Event {
	return r.Events()
}

func (r *Replayer) Commands() []Command {
	if r == nil {
		return nil
	}
	out := make([]Command, len(r.commands))
	copy(out, r.commands)
	return out
}

func (r *Replayer) IsTerminal() bool {
	return r != nil && r.terminal
}

func (r *Replayer) IsRecording() bool {
	return r != nil && r.recording
}

func (r *Replayer) setCancellationHandler(handler func()) {
	if r != nil {
		r.onCancelRequested = handler
	}
}

// ReplayCommands validates a command stream against a history snapshot.
func ReplayCommands(history interface{}, commands []Command) error {
	return NewReplayer(history).ReplayCommands(commands...)
}

// Replay executes workflow code against a history snapshot.
func Replay(history interface{}, workflow WorkflowFunc) error {
	return NewReplayer(history).Run(workflow)
}

func IsNonDeterministic(err error) bool {
	return errors.Is(err, ErrNonDeterministicWorkflow)
}
