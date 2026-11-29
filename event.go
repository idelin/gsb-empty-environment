package workflow

import (
	"fmt"
	"sync"
	"time"
)

// EventType identifies an immutable workflow history event.
type EventType string

// EventKind is an alias for EventType.
type EventKind = EventType

const (
	EventTypeWorkflowExecutionStarted         EventType = "WorkflowExecutionStarted"
	EventTypeWorkflowExecutionCompleted       EventType = "WorkflowExecutionCompleted"
	EventTypeWorkflowExecutionFailed          EventType = "WorkflowExecutionFailed"
	EventTypeWorkflowExecutionCanceled        EventType = "WorkflowExecutionCanceled"
	EventTypeWorkflowExecutionTerminated      EventType = "WorkflowExecutionTerminated"
	EventTypeWorkflowExecutionCancelRequested EventType = "WorkflowExecutionCancelRequested"

	EventTypeActivityTaskScheduled       EventType = "ActivityTaskScheduled"
	EventTypeActivityTaskStarted         EventType = "ActivityTaskStarted"
	EventTypeActivityTaskCompleted       EventType = "ActivityTaskCompleted"
	EventTypeActivityTaskFailed          EventType = "ActivityTaskFailed"
	EventTypeActivityTaskTimedOut        EventType = "ActivityTaskTimedOut"
	EventTypeActivityTaskCancelRequested EventType = "ActivityTaskCancelRequested"
	EventTypeActivityTaskCanceled        EventType = "ActivityTaskCanceled"

	EventTypeTimerStarted  EventType = "TimerStarted"
	EventTypeTimerFired    EventType = "TimerFired"
	EventTypeTimerCanceled EventType = "TimerCanceled"

	EventTypeStartChildWorkflowExecutionInitiated EventType = "StartChildWorkflowExecutionInitiated"
	EventTypeChildWorkflowExecutionStarted        EventType = "ChildWorkflowExecutionStarted"
	EventTypeChildWorkflowExecutionCompleted      EventType = "ChildWorkflowExecutionCompleted"
	EventTypeChildWorkflowExecutionFailed         EventType = "ChildWorkflowExecutionFailed"
	EventTypeChildWorkflowExecutionCanceled       EventType = "ChildWorkflowExecutionCanceled"
	EventTypeChildWorkflowExecutionTimedOut       EventType = "ChildWorkflowExecutionTimedOut"

	EventTypeSignalExternalWorkflowExecutionInitiated EventType = "SignalExternalWorkflowExecutionInitiated"
	EventTypeSignalExternalWorkflowExecutionFailed    EventType = "SignalExternalWorkflowExecutionFailed"
	EventTypeExternalWorkflowExecutionSignaled        EventType = "ExternalWorkflowExecutionSignaled"

	EventTypeMarkerRecorded     EventType = "MarkerRecorded"
	EventTypeSideEffectRecorded EventType = "SideEffectRecorded"
)

const (
	WorkflowExecutionStarted         = EventTypeWorkflowExecutionStarted
	WorkflowExecutionCompleted       = EventTypeWorkflowExecutionCompleted
	WorkflowExecutionFailed          = EventTypeWorkflowExecutionFailed
	WorkflowExecutionCanceled        = EventTypeWorkflowExecutionCanceled
	WorkflowExecutionTerminated      = EventTypeWorkflowExecutionTerminated
	WorkflowExecutionCancelRequested = EventTypeWorkflowExecutionCancelRequested

	ActivityTaskScheduled       = EventTypeActivityTaskScheduled
	ActivityTaskStarted         = EventTypeActivityTaskStarted
	ActivityTaskCompleted       = EventTypeActivityTaskCompleted
	ActivityTaskFailed          = EventTypeActivityTaskFailed
	ActivityTaskTimedOut        = EventTypeActivityTaskTimedOut
	ActivityTaskCancelRequested = EventTypeActivityTaskCancelRequested
	ActivityTaskCanceled        = EventTypeActivityTaskCanceled

	TimerStarted  = EventTypeTimerStarted
	TimerFired    = EventTypeTimerFired
	TimerCanceled = EventTypeTimerCanceled

	StartChildWorkflowExecutionInitiated = EventTypeStartChildWorkflowExecutionInitiated
	ChildWorkflowExecutionStarted        = EventTypeChildWorkflowExecutionStarted
	ChildWorkflowExecutionCompleted      = EventTypeChildWorkflowExecutionCompleted
	ChildWorkflowExecutionFailed         = EventTypeChildWorkflowExecutionFailed
	ChildWorkflowExecutionCanceled       = EventTypeChildWorkflowExecutionCanceled
	ChildWorkflowExecutionTimedOut       = EventTypeChildWorkflowExecutionTimedOut

	SignalExternalWorkflowExecutionInitiated = EventTypeSignalExternalWorkflowExecutionInitiated
	SignalExternalWorkflowExecutionFailed    = EventTypeSignalExternalWorkflowExecutionFailed
	ExternalWorkflowExecutionSignaled        = EventTypeExternalWorkflowExecutionSignaled

	MarkerRecorded = EventTypeMarkerRecorded
)

const (
	EventWorkflowExecutionStarted                 = EventTypeWorkflowExecutionStarted
	EventWorkflowExecutionCompleted               = EventTypeWorkflowExecutionCompleted
	EventWorkflowExecutionFailed                  = EventTypeWorkflowExecutionFailed
	EventWorkflowExecutionCanceled                = EventTypeWorkflowExecutionCanceled
	EventWorkflowExecutionTerminated              = EventTypeWorkflowExecutionTerminated
	EventWorkflowExecutionCancelRequested         = EventTypeWorkflowExecutionCancelRequested
	EventActivityTaskScheduled                    = EventTypeActivityTaskScheduled
	EventActivityTaskStarted                      = EventTypeActivityTaskStarted
	EventActivityTaskCompleted                    = EventTypeActivityTaskCompleted
	EventActivityTaskFailed                       = EventTypeActivityTaskFailed
	EventActivityTaskTimedOut                     = EventTypeActivityTaskTimedOut
	EventActivityTaskCancelRequested              = EventTypeActivityTaskCancelRequested
	EventActivityTaskCanceled                     = EventTypeActivityTaskCanceled
	EventTimerStarted                             = EventTypeTimerStarted
	EventTimerFired                               = EventTypeTimerFired
	EventTimerCanceled                            = EventTypeTimerCanceled
	EventStartChildWorkflowExecutionInitiated     = EventTypeStartChildWorkflowExecutionInitiated
	EventChildWorkflowExecutionStarted            = EventTypeChildWorkflowExecutionStarted
	EventChildWorkflowExecutionCompleted          = EventTypeChildWorkflowExecutionCompleted
	EventChildWorkflowExecutionFailed             = EventTypeChildWorkflowExecutionFailed
	EventChildWorkflowExecutionCanceled           = EventTypeChildWorkflowExecutionCanceled
	EventChildWorkflowExecutionTimedOut           = EventTypeChildWorkflowExecutionTimedOut
	EventSignalExternalWorkflowExecutionInitiated = EventTypeSignalExternalWorkflowExecutionInitiated
	EventSignalExternalWorkflowExecutionFailed    = EventTypeSignalExternalWorkflowExecutionFailed
	EventExternalWorkflowExecutionSignaled        = EventTypeExternalWorkflowExecutionSignaled
	EventMarkerRecorded                           = EventTypeMarkerRecorded
	EventSideEffectRecorded                       = EventTypeSideEffectRecorded

	EventTypeActivityScheduled = EventTypeActivityTaskScheduled
	EventTypeWorkflowCanceled  = EventTypeWorkflowExecutionCanceled
)

// Event is one append-only entry in a workflow history.
type Event struct {
	ID        int64
	EventID   int64
	Type      EventType
	Timestamp time.Time

	WorkflowID   string
	RunID        string
	WorkflowType string
	Name         string

	ActivityID             string
	ActivityType           string
	ActivityName           string
	ScheduledEventID       int64
	StartedEventID         int64
	Attempt                int
	ScheduleToStartTimeout time.Duration
	StartToCloseTimeout    time.Duration
	ScheduleToCloseTimeout time.Duration
	HeartbeatTimeout       time.Duration

	TimerID   string
	TimerName string
	Duration  time.Duration

	ChildWorkflowID   string
	ChildWorkflowType string
	ChildWorkflowName string
	CancellationType  CancellationType

	SignalName       string
	SignalTarget     string
	TargetWorkflowID string
	TargetRunID      string

	ChangeID   string
	MarkerName string
	Version    int

	Result      []byte
	Payload     []byte
	Details     []byte
	ErrorType   string
	Failure     string
	TimeoutType TimeoutType
}

func (e Event) id() int64 {
	if e.EventID != 0 {
		return e.EventID
	}
	return e.ID
}

func (e Event) markerID() string {
	if e.ChangeID != "" {
		return e.ChangeID
	}
	if e.MarkerName != "" {
		return e.MarkerName
	}
	return e.Name
}

func (e Event) activityTypeValue() string {
	if e.ActivityType != "" {
		return e.ActivityType
	}
	if e.ActivityName != "" {
		return e.ActivityName
	}
	return e.Name
}

func (e Event) timerIDValue() string {
	if e.TimerID != "" {
		return e.TimerID
	}
	return e.TimerName
}

func (e Event) childTypeValue() string {
	if e.ChildWorkflowType != "" {
		return e.ChildWorkflowType
	}
	if e.ChildWorkflowName != "" {
		return e.ChildWorkflowName
	}
	return e.Name
}

func (e Event) signalNameValue() string {
	if e.SignalName != "" {
		return e.SignalName
	}
	return e.Name
}

func (e Event) signalTargetValue() string {
	if e.TargetWorkflowID != "" {
		return e.TargetWorkflowID
	}
	return e.SignalTarget
}

// Clone returns a deep copy. Byte slices are never shared with stored history.
func (e Event) Clone() Event {
	e.Result = cloneBytes(e.Result)
	e.Payload = cloneBytes(e.Payload)
	e.Details = cloneBytes(e.Details)
	return e
}

// History is a concurrency-safe append-only event log. Readers always receive
// copies, so a stored event cannot be mutated through a returned slice.
type History struct {
	mu     sync.RWMutex
	events []Event
	nextID int64
}

// EventHistory is an alias kept for callers that prefer the explicit name.
type EventHistory = History

// EventLog is an alias for History.
type EventLog = History

func NewHistory(events ...Event) *History {
	h := &History{nextID: 1}
	for _, event := range events {
		if err := h.Append(event); err != nil {
			panic(err)
		}
	}
	return h
}

func NewEventHistory(events ...Event) *History {
	return NewHistory(events...)
}

func NewEventLog(events ...Event) *History {
	return NewHistory(events...)
}

// Append adds one event. Event IDs are assigned monotonically when omitted.
func (h *History) Append(event Event) error {
	if h == nil {
		return fmt.Errorf("workflow: append to nil history")
	}
	event = event.Clone()
	h.mu.Lock()
	defer h.mu.Unlock()
	if event.Type == "" {
		return fmt.Errorf("%w: empty event type", ErrInvalidState)
	}
	id := event.id()
	if id == 0 {
		id = h.nextID
	}
	if len(h.events) > 0 && id <= h.events[len(h.events)-1].id() {
		return fmt.Errorf("%w: got %d after %d", ErrNonMonotonicEvent, id, h.events[len(h.events)-1].id())
	}
	event.ID = id
	event.EventID = id
	h.events = append(h.events, event)
	if id >= h.nextID {
		h.nextID = id + 1
	}
	return nil
}

func (h *History) AppendEvent(event Event) error {
	return h.Append(event)
}

func (h *History) AppendAll(events ...Event) error {
	for _, event := range events {
		if err := h.Append(event); err != nil {
			return err
		}
	}
	return nil
}

// Events returns a deep copy of the complete history.
func (h *History) Events() []Event {
	if h == nil {
		return nil
	}
	h.mu.RLock()
	defer h.mu.RUnlock()
	out := make([]Event, len(h.events))
	for i := range h.events {
		out[i] = h.events[i].Clone()
	}
	return out
}

func (h *History) Snapshot() []Event {
	return h.Events()
}

func (h *History) GetEvents() []Event {
	return h.Events()
}

func (h *History) AllEvents() []Event {
	return h.Events()
}

func (h *History) Len() int {
	if h == nil {
		return 0
	}
	h.mu.RLock()
	defer h.mu.RUnlock()
	return len(h.events)
}

func (h *History) Event(id int64) (Event, bool) {
	if h == nil {
		return Event{}, false
	}
	h.mu.RLock()
	defer h.mu.RUnlock()
	for _, event := range h.events {
		if event.id() == id {
			return event.Clone(), true
		}
	}
	return Event{}, false
}

func (h *History) At(index int) (Event, bool) {
	if h == nil {
		return Event{}, false
	}
	h.mu.RLock()
	defer h.mu.RUnlock()
	if index < 0 || index >= len(h.events) {
		return Event{}, false
	}
	return h.events[index].Clone(), true
}

func (h *History) Clone() *History {
	return NewHistory(h.Events()...)
}

// WithEvent returns a new history and never mutates the receiver.
func (h *History) WithEvent(event Event) (*History, error) {
	clone := h.Clone()
	if err := clone.Append(event); err != nil {
		return nil, err
	}
	return clone, nil
}

func (h *History) AppendImmutable(event Event) (*History, error) {
	return h.WithEvent(event)
}

func cloneBytes(in []byte) []byte {
	if in == nil {
		return nil
	}
	return append([]byte(nil), in...)
}
