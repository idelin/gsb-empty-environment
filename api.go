package workflow

import "time"

// GetVersion is the package-level form of WorkflowContext.GetVersion.
func GetVersion(ctx interface{}, changeID string, minSupported, maxSupported int) (int, error) {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return 0, ErrInvalidState
	}
	return workflowCtx.GetVersion(changeID, minSupported, maxSupported)
}

// ScheduleActivity is the package-level form of
// WorkflowContext.ScheduleActivity.
func ScheduleActivity(ctx interface{}, args ...interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.ScheduleActivity(args...)
}

func StartTimer(ctx interface{}, args ...interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.StartTimer(args...)
}

func Sleep(ctx interface{}, duration time.Duration) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.Sleep(duration)
}

func StartChildWorkflow(ctx interface{}, args ...interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.StartChildWorkflow(args...)
}

func RequestCancelActivity(ctx interface{}, activityID interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.RequestCancelActivity(activityID)
}

func SignalExternal(ctx interface{}, args ...interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.SignalExternal(args...)
}

func CompleteWorkflow(ctx interface{}, args ...interface{}) error {
	workflowCtx := workflowContextOf(ctx)
	if workflowCtx == nil {
		return ErrInvalidState
	}
	return workflowCtx.CompleteWorkflow(args...)
}

func Reconnect(ctx *WorkflowContext) *WorkflowContext {
	if ctx == nil {
		return NewWorkflowContext()
	}
	return ctx.DisconnectedContext()
}

func Disconnect(ctx *WorkflowContext) *WorkflowContext {
	return Reconnect(ctx)
}

func workflowContextOf(value interface{}) *WorkflowContext {
	switch ctx := value.(type) {
	case *WorkflowContext:
		return ctx
	case interface{ WorkflowContext() *WorkflowContext }:
		return ctx.WorkflowContext()
	default:
		return nil
	}
}
