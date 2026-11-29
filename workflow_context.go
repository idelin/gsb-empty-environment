package workflow

import (
	"context"
	"fmt"
	"sync"
	"time"
)

type activityResource interface {
	cancellationResource
	activityOptions() ActivityOptions
}

// WorkflowContext is the deterministic API exposed to workflow code.
type WorkflowContext struct {
	replayer *Replayer
	scope    *CancellationScope

	disconnected bool
	mu           sync.Mutex
	activities   map[string]*ActivityExecution
	children     map[string]*ChildWorkflowExecution
}

// Context is an alias for WorkflowContext.
type Context = WorkflowContext

func NewWorkflowContext(replayers ...*Replayer) *WorkflowContext {
	var replayer *Replayer
	if len(replayers) > 0 {
		replayer = replayers[0]
	}
	if replayer == nil {
		replayer = NewRecorder()
	}
	ctx := &WorkflowContext{
		replayer:   replayer,
		scope:      NewRootCancellationScope(),
		activities: make(map[string]*ActivityExecution),
		children:   make(map[string]*ChildWorkflowExecution),
	}
	replayer.setCancellationHandler(ctx.RequestCancel)
	return ctx
}

func NewContext(replayers ...*Replayer) *WorkflowContext {
	return NewWorkflowContext(replayers...)
}

func (c *WorkflowContext) Replayer() *Replayer {
	if c == nil {
		return nil
	}
	return c.replayer
}

func (c *WorkflowContext) GoContext() context.Context {
	if c == nil || c.scope == nil {
		return context.Background()
	}
	return c.scope.Context()
}

func (c *WorkflowContext) Context() context.Context {
	return c.GoContext()
}

func (c *WorkflowContext) Deadline() (time.Time, bool) {
	return c.GoContext().Deadline()
}

func (c *WorkflowContext) Value(key interface{}) interface{} {
	return c.GoContext().Value(key)
}

func (c *WorkflowContext) Done() <-chan struct{} {
	if c == nil || c.scope == nil {
		ch := make(chan struct{})
		close(ch)
		return ch
	}
	return c.scope.Done()
}

func (c *WorkflowContext) Err() error {
	if c == nil || c.scope == nil {
		return nil
	}
	return c.scope.Err()
}

func (c *WorkflowContext) CancellationScope() *CancellationScope {
	if c == nil {
		return nil
	}
	return c.scope
}

func (c *WorkflowContext) IsCanceled() bool {
	return c != nil && c.scope != nil && c.scope.IsCanceled()
}

func (c *WorkflowContext) checkActive() error {
	if c == nil {
		return fmt.Errorf("workflow: nil context")
	}
	if !c.disconnected && c.scope != nil && c.scope.Err() != nil {
		return fmt.Errorf("%w: %v", ErrWorkflowCanceled, c.scope.Err())
	}
	return nil
}

func (c *WorkflowContext) GetVersion(changeID string, minSupported, maxSupported int) (int, error) {
	if c == nil || c.replayer == nil {
		return 0, ErrInvalidState
	}
	return c.replayer.GetVersion(changeID, minSupported, maxSupported)
}

func (c *WorkflowContext) ScheduleActivity(args ...interface{}) error {
	if err := c.checkActive(); err != nil {
		return err
	}
	opts, err := parseActivityArgs(args, c.replayer.commandNo+1)
	if err != nil {
		return err
	}
	cmd := Command{
		Type:         CommandTypeScheduleActivity,
		ActivityID:   opts.activityID(),
		ActivityType: opts.activityType(),
	}
	if err := c.replayer.emit(cmd); err != nil {
		return err
	}
	activity := newActivityExecution(opts, c.replayer)
	c.registerActivity(activity)
	return nil
}

func (c *WorkflowContext) ScheduleActivityWithOptions(opts ActivityOptions) error {
	return c.ScheduleActivity(opts)
}

func (c *WorkflowContext) StartActivity(args ...interface{}) (*ActivityExecution, error) {
	if err := c.checkActive(); err != nil {
		return nil, err
	}
	opts, err := parseActivityArgs(args, c.replayer.commandNo+1)
	if err != nil {
		return nil, err
	}
	cmd := Command{
		Type:         CommandTypeScheduleActivity,
		ActivityID:   opts.activityID(),
		ActivityType: opts.activityType(),
	}
	if err := c.replayer.emit(cmd); err != nil {
		return nil, err
	}
	activity := newActivityExecution(opts, c.replayer)
	c.registerActivity(activity)
	return activity, nil
}

func (c *WorkflowContext) ExecuteActivity(args ...interface{}) error {
	return c.ScheduleActivity(args...)
}

func (c *WorkflowContext) ExecuteActivityWithOptions(opts ActivityOptions) error {
	return c.ScheduleActivity(opts)
}

func (c *WorkflowContext) StartTimer(args ...interface{}) error {
	if err := c.checkActive(); err != nil {
		return err
	}
	return c.replayer.StartTimer(args...)
}

func (c *WorkflowContext) Sleep(duration time.Duration) error {
	return c.replayer.StartTimer(duration)
}

func (c *WorkflowContext) StartChildWorkflow(args ...interface{}) error {
	if err := c.checkActive(); err != nil {
		return err
	}
	opts, err := parseChildArgs(args)
	if err != nil {
		return err
	}
	cmd := Command{
		Type:              CommandTypeStartChildWorkflow,
		ChildWorkflowID:   opts.workflowID(),
		ChildWorkflowType: opts.workflowType(),
		CancellationType:  defaultCancellationType(opts.CancellationType),
	}
	if err := c.replayer.emit(cmd); err != nil {
		return err
	}
	child := NewChildWorkflow(opts.workflowID(), opts.workflowType(), opts.CancellationType)
	c.registerChild(child)
	return nil
}

func (c *WorkflowContext) StartChildWorkflowWithOptions(opts ChildWorkflowOptions) error {
	return c.StartChildWorkflow(opts)
}

func (c *WorkflowContext) RequestCancelActivity(activityID interface{}) error {
	if err := c.checkActive(); err != nil {
		return err
	}
	id, err := identifierArg(activityID)
	if err != nil {
		return err
	}
	if err := c.replayer.RequestCancelActivity(id); err != nil {
		return err
	}
	c.mu.Lock()
	activity := c.activities[id]
	c.mu.Unlock()
	if activity != nil {
		activity.RequestCancel(activity.CancellationType)
	}
	return nil
}

func (c *WorkflowContext) SignalExternal(args ...interface{}) error {
	if err := c.checkActive(); err != nil {
		return err
	}
	return c.replayer.SignalExternal(args...)
}

func (c *WorkflowContext) CompleteWorkflow(args ...interface{}) error {
	return c.replayer.CompleteWorkflow(args...)
}

func (c *WorkflowContext) DisconnectedContext() *WorkflowContext {
	if c == nil {
		return NewWorkflowContext(nil)
	}
	return &WorkflowContext{
		replayer:     c.replayer,
		scope:        NewRootCancellationScope(),
		disconnected: true,
		activities:   make(map[string]*ActivityExecution),
		children:     make(map[string]*ChildWorkflowExecution),
	}
}

func (c *WorkflowContext) Disconnect() *WorkflowContext {
	return c.DisconnectedContext()
}

func (c *WorkflowContext) Disconnected() *WorkflowContext {
	return c.DisconnectedContext()
}

func NewDisconnectedWorkflowContext(parent *WorkflowContext) *WorkflowContext {
	if parent == nil {
		return NewWorkflowContext(nil)
	}
	return parent.DisconnectedContext()
}

// RequestCancel triggers cancellation propagation. It is non-blocking; use
// WaitForCancellation (or CancelAndWait) to wait for confirmed terminal states.
func (c *WorkflowContext) RequestCancel() {
	if c == nil {
		return
	}
	if c.scope != nil {
		c.scope.Cancel()
	}
	c.propagateCancellation()
}

func (c *WorkflowContext) Cancel() {
	c.RequestCancel()
}

func (c *WorkflowContext) propagateCancellation() {
	c.mu.Lock()
	activities := make([]*ActivityExecution, 0, len(c.activities))
	for _, activity := range c.activities {
		activities = append(activities, activity)
	}
	children := make([]*ChildWorkflowExecution, 0, len(c.children))
	for _, child := range c.children {
		children = append(children, child)
	}
	c.mu.Unlock()
	for _, activity := range activities {
		activity.RequestCancel(activity.CancellationType)
	}
	for _, child := range children {
		child.RequestCancel(child.CancellationType)
	}
}

func (c *WorkflowContext) WaitForCancellation(contexts ...context.Context) error {
	return c.waitForCancellation(contextOrBackground(contexts...), false)
}

func (c *WorkflowContext) WaitForAllCancellation(contexts ...context.Context) error {
	return c.waitForCancellation(contextOrBackground(contexts...), true)
}

func (c *WorkflowContext) waitForCancellation(ctx context.Context, waitForAll bool) error {
	if c == nil {
		return nil
	}
	if ctx == nil {
		ctx = context.Background()
	}
	c.mu.Lock()
	resources := make([]cancellationResource, 0, len(c.activities)+len(c.children))
	for _, activity := range c.activities {
		resources = append(resources, activity)
	}
	for _, child := range c.children {
		resources = append(resources, child)
	}
	c.mu.Unlock()
	for _, resource := range resources {
		state := resource.Cancellation()
		if state == nil {
			continue
		}
		if state.IsAbandoned() {
			continue
		}
		if !waitForAll && state.Type() != CancellationTypeWaitCancellationCompleted {
			continue
		}
		if err := resource.WaitForCancellation(ctx); err != nil {
			return err
		}
	}
	return nil
}

func (c *WorkflowContext) CancelAndWait(contexts ...context.Context) error {
	c.RequestCancel()
	return c.WaitForCancellation(contexts...)
}

func (c *WorkflowContext) registerActivity(activity *ActivityExecution) {
	if c == nil || activity == nil {
		return
	}
	c.mu.Lock()
	c.activities[activity.ID] = activity
	c.mu.Unlock()
}

func (c *WorkflowContext) registerChild(child *ChildWorkflowExecution) {
	if c == nil || child == nil {
		return
	}
	c.mu.Lock()
	c.children[child.ID] = child
	c.mu.Unlock()
}

func (c *WorkflowContext) Activity(id string) (*ActivityExecution, bool) {
	if c == nil {
		return nil, false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	activity, ok := c.activities[id]
	return activity, ok
}

func (c *WorkflowContext) Child(id string) (*ChildWorkflowExecution, bool) {
	if c == nil {
		return nil, false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	child, ok := c.children[id]
	return child, ok
}

func (c *WorkflowContext) ActiveActivities() []*ActivityExecution {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]*ActivityExecution, 0, len(c.activities))
	for _, activity := range c.activities {
		out = append(out, activity)
	}
	return out
}

func (c *WorkflowContext) ActiveChildren() []*ChildWorkflowExecution {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]*ChildWorkflowExecution, 0, len(c.children))
	for _, child := range c.children {
		out = append(out, child)
	}
	return out
}
