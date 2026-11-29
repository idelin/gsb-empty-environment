package workflow

import (
	"fmt"
	"time"
)

// CommandType identifies a command emitted by workflow code.
type CommandType string

// CommandKind is an alias for CommandType.
type CommandKind = CommandType

const (
	CommandTypeScheduleActivity           CommandType = "ScheduleActivity"
	CommandTypeStartTimer                 CommandType = "StartTimer"
	CommandTypeStartChildWorkflow         CommandType = "StartChildWorkflow"
	CommandTypeRequestCancelActivity      CommandType = "RequestCancelActivity"
	CommandTypeSignalExternal             CommandType = "SignalExternal"
	CommandTypeCompleteWorkflow           CommandType = "CompleteWorkflow"
	CommandTypeRecordMarker               CommandType = "RecordMarker"
	CommandTypeRequestCancelChildWorkflow CommandType = "RequestCancelChildWorkflow"
)

const (
	CommandScheduleActivity           = CommandTypeScheduleActivity
	CommandStartTimer                 = CommandTypeStartTimer
	CommandStartChildWorkflow         = CommandTypeStartChildWorkflow
	CommandRequestCancelActivity      = CommandTypeRequestCancelActivity
	CommandSignalExternal             = CommandTypeSignalExternal
	CommandCompleteWorkflow           = CommandTypeCompleteWorkflow
	CommandRecordMarker               = CommandTypeRecordMarker
	CommandRequestCancelChildWorkflow = CommandTypeRequestCancelChildWorkflow
)

// Command is the canonical representation used by the replay validator.
type Command struct {
	Type        CommandType
	CommandType CommandType
	Kind        CommandType
	CommandID   string

	ActivityID   string
	ActivityType string
	ActivityName string
	Name         string

	TimerID  string
	Duration time.Duration

	ChildWorkflowID   string
	ChildWorkflowType string
	ChildWorkflowName string
	CancellationType  CancellationType

	SignalName       string
	TargetWorkflowID string
	TargetRunID      string
	Payload          []byte

	ChangeID   string
	MarkerName string
	Version    int

	Outcome EventType
	Result  []byte
}

func (c Command) kind() CommandType {
	if c.Type != "" {
		return c.Type
	}
	if c.CommandType != "" {
		return c.CommandType
	}
	return c.Kind
}

func (c Command) activityTypeValue() string {
	if c.ActivityType != "" {
		return c.ActivityType
	}
	if c.ActivityName != "" {
		return c.ActivityName
	}
	return c.Name
}

func (c Command) childTypeValue() string {
	if c.ChildWorkflowType != "" {
		return c.ChildWorkflowType
	}
	return c.ChildWorkflowName
}

// ActivityOptions configures one activity attempt series.
type ActivityOptions struct {
	ID           string
	ActivityID   string
	Type         string
	ActivityType string
	Name         string
	ActivityName string

	ScheduleToStartTimeout time.Duration
	StartToCloseTimeout    time.Duration
	ScheduleToCloseTimeout time.Duration
	HeartbeatTimeout       time.Duration
	ScheduleToStart        time.Duration
	StartToClose           time.Duration
	ScheduleToClose        time.Duration
	Heartbeat              time.Duration

	RetryPolicy      RetryPolicy
	CancellationType CancellationType
}

func (o ActivityOptions) activityID() string {
	if o.ActivityID != "" {
		return o.ActivityID
	}
	return o.ID
}

func (o ActivityOptions) activityType() string {
	if o.ActivityType != "" {
		return o.ActivityType
	}
	if o.ActivityName != "" {
		return o.ActivityName
	}
	if o.Name != "" {
		return o.Name
	}
	return o.Type
}

// TimerOptions configures a durable timer.
type TimerOptions struct {
	ID       string
	TimerID  string
	Duration time.Duration
}

func (o TimerOptions) timerID() string {
	if o.TimerID != "" {
		return o.TimerID
	}
	return o.ID
}

// ChildWorkflowOptions configures a child workflow command.
type ChildWorkflowOptions struct {
	ID           string
	WorkflowID   string
	Type         string
	WorkflowType string
	Name         string

	CancellationType CancellationType
}

func (o ChildWorkflowOptions) workflowID() string {
	if o.WorkflowID != "" {
		return o.WorkflowID
	}
	return o.ID
}

func (o ChildWorkflowOptions) workflowType() string {
	if o.WorkflowType != "" {
		return o.WorkflowType
	}
	if o.Name != "" {
		return o.Name
	}
	return o.Type
}

// SignalOptions configures an external workflow signal.
type SignalOptions struct {
	SignalName       string
	Name             string
	TargetWorkflowID string
	WorkflowID       string
	TargetRunID      string
	Payload          []byte
}

func (o SignalOptions) targetWorkflowID() string {
	if o.TargetWorkflowID != "" {
		return o.TargetWorkflowID
	}
	return o.WorkflowID
}

func (o SignalOptions) signalName() string {
	if o.SignalName != "" {
		return o.SignalName
	}
	return o.Name
}

// CompleteWorkflowOptions selects the terminal event emitted by
// CompleteWorkflow.
type CompleteWorkflowOptions struct {
	Outcome EventType
	Result  []byte
}

func activityOptionsFromCommand(cmd Command) ActivityOptions {
	return ActivityOptions{
		ActivityID:   cmd.ActivityID,
		ActivityType: cmd.ActivityType,
	}
}

func (c Command) markerID() string {
	if c.ChangeID != "" {
		return c.ChangeID
	}
	if c.MarkerName != "" {
		return c.MarkerName
	}
	return c.Name
}

func parseActivityArgs(args []interface{}, sequence int) (ActivityOptions, error) {
	var opts ActivityOptions
	switch len(args) {
	case 0:
	case 1:
		switch value := args[0].(type) {
		case ActivityOptions:
			opts = value
		case *ActivityOptions:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil activity options")
			}
			opts = *value
		case ActivityCommand:
			opts = value.Options
			if opts.activityType() == "" {
				opts.ActivityType = value.ActivityType
			}
			if opts.activityID() == "" {
				opts.ActivityID = value.ActivityID
			}
		case *ActivityCommand:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil activity command")
			}
			opts = value.Options
			if opts.activityType() == "" {
				opts.ActivityType = value.ActivityType
			}
			if opts.activityID() == "" {
				opts.ActivityID = value.ActivityID
			}
		case Command:
			opts = activityOptionsFromCommand(value)
		case *Command:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil command")
			}
			opts = activityOptionsFromCommand(*value)
		case string:
			opts.ActivityType = value
		default:
			return opts, fmt.Errorf("workflow: unsupported ScheduleActivity argument %T", value)
		}
	case 2:
		activityType, okType := args[0].(string)
		activityID, okID := args[1].(string)
		if !okType || !okID {
			return opts, fmt.Errorf("workflow: ScheduleActivity(type, id) requires two strings")
		}
		opts.ActivityType = activityType
		opts.ActivityID = activityID
	default:
		return opts, fmt.Errorf("workflow: ScheduleActivity accepts options or (type, id)")
	}
	if opts.activityID() == "" {
		opts.ActivityID = fmt.Sprintf("activity-%d", sequence)
	}
	if opts.activityType() == "" {
		return opts, fmt.Errorf("workflow: activity type is required")
	}
	return opts, nil
}

func parseTimerArgs(args []interface{}, sequence int) (TimerOptions, error) {
	var opts TimerOptions
	switch len(args) {
	case 0:
	case 1:
		switch value := args[0].(type) {
		case TimerOptions:
			opts = value
		case *TimerOptions:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil timer options")
			}
			opts = *value
		case Command:
			opts.TimerID = value.TimerID
			opts.Duration = value.Duration
		case *Command:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil command")
			}
			opts.TimerID = value.TimerID
			opts.Duration = value.Duration
		case string:
			opts.TimerID = value
		case time.Duration:
			opts.Duration = value
		default:
			return opts, fmt.Errorf("workflow: unsupported StartTimer argument %T", value)
		}
	case 2:
		timerID, okID := args[0].(string)
		switch value := args[1].(type) {
		case time.Duration:
			if !okID {
				return opts, fmt.Errorf("workflow: StartTimer(id, duration) requires a string id")
			}
			opts.TimerID = timerID
			opts.Duration = value
		case int:
			if !okID {
				return opts, fmt.Errorf("workflow: StartTimer(id, duration) requires a string id")
			}
			opts.TimerID = timerID
			opts.Duration = time.Duration(value)
		case int64:
			if !okID {
				return opts, fmt.Errorf("workflow: StartTimer(id, duration) requires a string id")
			}
			opts.TimerID = timerID
			opts.Duration = time.Duration(value)
		case TimerOptions:
			opts = value
			opts.TimerID = timerID
		default:
			return opts, fmt.Errorf("workflow: unsupported StartTimer duration %T", value)
		}
	default:
		return opts, fmt.Errorf("workflow: StartTimer accepts options or (id, duration)")
	}
	if opts.timerID() == "" {
		opts.TimerID = fmt.Sprintf("timer-%d", sequence)
	}
	return opts, nil
}

func parseChildArgs(args []interface{}) (ChildWorkflowOptions, error) {
	var opts ChildWorkflowOptions
	switch len(args) {
	case 1:
		switch value := args[0].(type) {
		case ChildWorkflowOptions:
			opts = value
		case *ChildWorkflowOptions:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil child workflow options")
			}
			opts = *value
		case Command:
			opts.WorkflowID = value.ChildWorkflowID
			opts.WorkflowType = value.ChildWorkflowType
			opts.CancellationType = value.CancellationType
		case *Command:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil command")
			}
			opts.WorkflowID = value.ChildWorkflowID
			opts.WorkflowType = value.ChildWorkflowType
			opts.CancellationType = value.CancellationType
		default:
			return opts, fmt.Errorf("workflow: unsupported StartChildWorkflow argument %T", value)
		}
	case 2:
		workflowType, okType := args[0].(string)
		workflowID, okID := args[1].(string)
		if !okType || !okID {
			return opts, fmt.Errorf("workflow: StartChildWorkflow(type, id) requires two strings")
		}
		opts.WorkflowType = workflowType
		opts.WorkflowID = workflowID
	default:
		return opts, fmt.Errorf("workflow: StartChildWorkflow requires options or (type, id)")
	}
	if opts.workflowType() == "" || opts.workflowID() == "" {
		return opts, fmt.Errorf("workflow: child workflow type and id are required")
	}
	return opts, nil
}

func parseSignalArgs(args []interface{}) (SignalOptions, error) {
	var opts SignalOptions
	switch len(args) {
	case 0:
	case 1:
		switch value := args[0].(type) {
		case SignalOptions:
			opts = value
		case *SignalOptions:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil signal options")
			}
			opts = *value
		case string:
			opts.SignalName = value
		case Command:
			opts.SignalName = value.SignalName
			opts.TargetWorkflowID = value.TargetWorkflowID
			opts.TargetRunID = value.TargetRunID
			opts.Payload = cloneBytes(value.Payload)
		case *Command:
			if value == nil {
				return opts, fmt.Errorf("workflow: nil command")
			}
			opts.SignalName = value.SignalName
			opts.TargetWorkflowID = value.TargetWorkflowID
			opts.TargetRunID = value.TargetRunID
			opts.Payload = cloneBytes(value.Payload)
		default:
			return opts, fmt.Errorf("workflow: unsupported SignalExternal argument %T", value)
		}
	default:
		if name, ok := args[0].(string); ok {
			if payload, okPayload := args[1].([]byte); okPayload && len(args) == 2 {
				opts.SignalName = name
				opts.Payload = cloneBytes(payload)
				break
			}
		}
		target, okTarget := args[0].(string)
		name, okName := args[1].(string)
		if !okTarget || !okName {
			return opts, fmt.Errorf("workflow: SignalExternal(target, name, payload...) requires strings")
		}
		opts.TargetWorkflowID = target
		opts.SignalName = name
		if len(args) > 2 {
			payload, ok := args[2].([]byte)
			if !ok {
				return opts, fmt.Errorf("workflow: signal payload must be []byte")
			}
			opts.Payload = cloneBytes(payload)
		}
		if len(args) > 3 {
			return opts, fmt.Errorf("workflow: too many SignalExternal arguments")
		}
	}
	if opts.signalName() == "" {
		return opts, fmt.Errorf("workflow: signal name is required")
	}
	return opts, nil
}

// ActivityCommand is a convenience command shape for scheduled activities.
type ActivityCommand struct {
	Options      ActivityOptions
	ActivityID   string
	ActivityType string
}

type ScheduleActivityCommand = ActivityCommand
type ActivityRetryPolicy = RetryPolicy
type ScheduleActivityOptions = ActivityOptions
type StartChildWorkflowOptions = ChildWorkflowOptions
type SignalExternalOptions = SignalOptions
