package workflow

import (
	"context"
	"fmt"
	"sync"
)

// CancellationType controls how a parent workflow waits for cancellation of a
// child operation.
type CancellationType string

const (
	CancellationTypeTryCancel                 CancellationType = "TRY_CANCEL"
	CancellationTypeWaitCancellationCompleted CancellationType = "WAIT_CANCELLATION_COMPLETED"
	CancellationTypeAbandon                   CancellationType = "ABANDON"
)

const (
	TRY_CANCEL                  = CancellationTypeTryCancel
	WAIT_CANCELLATION_COMPLETED = CancellationTypeWaitCancellationCompleted
	ABANDON                     = CancellationTypeAbandon
	CancellationTryCancel       = CancellationTypeTryCancel
	CancellationWaitCompleted   = CancellationTypeWaitCancellationCompleted
	CancellationAbandon         = CancellationTypeAbandon
)

// TimeoutType identifies one of the independent activity timeouts.
type TimeoutType string

const (
	TimeoutTypeScheduleToStart TimeoutType = "ScheduleToStart"
	TimeoutTypeStartToClose    TimeoutType = "StartToClose"
	TimeoutTypeScheduleToClose TimeoutType = "ScheduleToClose"
	TimeoutTypeHeartbeat       TimeoutType = "Heartbeat"
)

const (
	TimeoutScheduleToStart = TimeoutTypeScheduleToStart
	TimeoutStartToClose    = TimeoutTypeStartToClose
	TimeoutScheduleToClose = TimeoutTypeScheduleToClose
	TimeoutHeartbeat       = TimeoutTypeHeartbeat
	ScheduleToStartTimeout = TimeoutTypeScheduleToStart
	StartToCloseTimeout    = TimeoutTypeStartToClose
	ScheduleToCloseTimeout = TimeoutTypeScheduleToClose
	HeartbeatTimeout       = TimeoutTypeHeartbeat
)

// CancellationState tracks a cancel request and its confirmed terminal state.
type CancellationState struct {
	mu         sync.Mutex
	requested  bool
	confirmed  bool
	abandoned  bool
	cancelType CancellationType
	done       chan struct{}
	closeOnce  sync.Once
}

func NewCancellationState() *CancellationState {
	return &CancellationState{done: make(chan struct{})}
}

func (s *CancellationState) Request(cancellationType CancellationType) {
	if s == nil {
		return
	}
	if cancellationType == "" {
		cancellationType = CancellationTypeTryCancel
	}
	s.mu.Lock()
	if s.requested {
		s.mu.Unlock()
		return
	}
	s.requested = true
	s.cancelType = cancellationType
	if cancellationType == CancellationTypeAbandon {
		s.abandoned = true
	}
	s.mu.Unlock()
	if cancellationType == CancellationTypeAbandon {
		s.close()
	}
}

func (s *CancellationState) ConfirmCanceled() {
	if s == nil {
		return
	}
	s.mu.Lock()
	s.requested = true
	s.confirmed = true
	if s.cancelType == "" {
		s.cancelType = CancellationTypeWaitCancellationCompleted
	}
	s.mu.Unlock()
	s.close()
}

func (s *CancellationState) close() {
	s.closeOnce.Do(func() {
		close(s.done)
	})
}

func (s *CancellationState) Done() <-chan struct{} {
	if s == nil {
		ch := make(chan struct{})
		close(ch)
		return ch
	}
	return s.done
}

func (s *CancellationState) IsRequested() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.requested
}

func (s *CancellationState) IsCanceled() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.confirmed
}

func (s *CancellationState) IsAbandoned() bool {
	if s == nil {
		return false
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.abandoned
}

func (s *CancellationState) Type() CancellationType {
	if s == nil {
		return ""
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.cancelType
}

func (s *CancellationState) Wait(contexts ...context.Context) error {
	if s == nil {
		return nil
	}
	ctx := contextOrBackground(contexts...)
	select {
	case <-s.Done():
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

// CancellationScope gives workflow code a cancelable context and a detached
// context for compensation.
type CancellationScope struct {
	ctx      context.Context
	cancel   context.CancelFunc
	parent   context.Context
	mu       sync.Mutex
	detached context.Context
}

func NewCancellationScope(parent context.Context) *CancellationScope {
	if parent == nil {
		parent = context.Background()
	}
	ctx, cancel := context.WithCancel(parent)
	return &CancellationScope{ctx: ctx, cancel: cancel, parent: parent}
}

func NewRootCancellationScope() *CancellationScope {
	return NewCancellationScope(context.Background())
}

func (s *CancellationScope) Context() context.Context {
	if s == nil {
		return context.Background()
	}
	return s.ctx
}

func (s *CancellationScope) Done() <-chan struct{} {
	if s == nil {
		ch := make(chan struct{})
		close(ch)
		return ch
	}
	return s.ctx.Done()
}

func (s *CancellationScope) Err() error {
	if s == nil {
		return nil
	}
	return s.ctx.Err()
}

func (s *CancellationScope) IsCanceled() bool {
	return s != nil && s.ctx.Err() != nil
}

func (s *CancellationScope) Cancel() {
	if s == nil {
		return
	}
	s.cancel()
}

// DisconnectedContext returns a context whose lifetime is independent from
// this scope. Canceling the parent scope does not cancel it.
func (s *CancellationScope) DisconnectedContext() context.Context {
	if s == nil {
		return context.Background()
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.detached == nil {
		s.detached = context.WithoutCancel(s.ctx)
	}
	return s.detached
}

// DisconnectedContext returns a context detached from parent cancellation.
func DisconnectedContext(parent ...context.Context) context.Context {
	if len(parent) == 0 || parent[0] == nil {
		return context.Background()
	}
	return context.WithoutCancel(parent[0])
}

func NewDisconnectedContext(parent ...context.Context) context.Context {
	return DisconnectedContext(parent...)
}

type cancellationResource interface {
	RequestCancel(CancellationType)
	WaitForCancellation(...context.Context) error
	Cancellation() *CancellationState
}

const (
	ChildWorkflowStateRunning   = "running"
	ChildWorkflowStateCanceling = "canceling"
	ChildWorkflowStateCompleted = "completed"
	ChildWorkflowStateFailed    = "failed"
	ChildWorkflowStateCanceled  = "canceled"
	ChildWorkflowStateAbandoned = "abandoned"
)

func contextOrBackground(contexts ...context.Context) context.Context {
	if len(contexts) > 0 && contexts[0] != nil {
		return contexts[0]
	}
	return context.Background()
}

func defaultCancellationType(cancellationType CancellationType) CancellationType {
	if cancellationType == "" {
		return CancellationTypeTryCancel
	}
	return cancellationType
}

// ChildWorkflowExecution is the parent-side cancellation state machine for a
// child workflow.
type ChildWorkflowExecution struct {
	ID               string
	Type             string
	CancellationType CancellationType

	mu           sync.Mutex
	state        string
	result       []byte
	err          error
	cancellation *CancellationState
}

func NewChildWorkflow(id, workflowType string, cancellationType CancellationType) *ChildWorkflowExecution {
	return &ChildWorkflowExecution{
		ID:               id,
		Type:             workflowType,
		CancellationType: defaultCancellationType(cancellationType),
		state:            ChildWorkflowStateRunning,
		cancellation:     NewCancellationState(),
	}
}

func (c *ChildWorkflowExecution) RequestCancel(cancellationType CancellationType) {
	if c == nil {
		return
	}
	cancellationType = defaultCancellationType(cancellationType)
	c.mu.Lock()
	if c.state != ChildWorkflowStateRunning {
		c.mu.Unlock()
		return
	}
	c.state = ChildWorkflowStateCanceling
	c.CancellationType = cancellationType
	if cancellationType == CancellationTypeAbandon {
		c.state = ChildWorkflowStateAbandoned
	}
	c.mu.Unlock()
	c.cancellation.Request(cancellationType)
}

func (c *ChildWorkflowExecution) Complete(result []byte) error {
	if c == nil {
		return ErrInvalidState
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.state != ChildWorkflowStateRunning && c.state != ChildWorkflowStateCanceling {
		return fmt.Errorf("%w: child workflow is %s", ErrInvalidState, c.state)
	}
	c.state = ChildWorkflowStateCompleted
	c.result = cloneBytes(result)
	c.cancellation.close()
	return nil
}

func (c *ChildWorkflowExecution) ConfirmCanceled() {
	if c == nil {
		return
	}
	c.mu.Lock()
	c.state = ChildWorkflowStateCanceled
	c.mu.Unlock()
	c.cancellation.ConfirmCanceled()
}

func (c *ChildWorkflowExecution) Fail(err error) {
	if c == nil {
		return
	}
	c.mu.Lock()
	c.state = ChildWorkflowStateFailed
	c.err = err
	c.mu.Unlock()
	c.cancellation.close()
}

func (c *ChildWorkflowExecution) WaitForCancellation(contexts ...context.Context) error {
	if c == nil {
		return nil
	}
	return c.cancellation.Wait(contexts...)
}

func (c *ChildWorkflowExecution) Cancellation() *CancellationState {
	if c == nil {
		return nil
	}
	return c.cancellation
}

func (c *ChildWorkflowExecution) Done() <-chan struct{} {
	if c == nil {
		ch := make(chan struct{})
		close(ch)
		return ch
	}
	return c.cancellation.Done()
}

func (c *ChildWorkflowExecution) State() string {
	if c == nil {
		return ""
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.state
}
