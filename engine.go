package workflow

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"
	"sync"
	"time"
)

type engineOptionsResolved struct {
	parallelism int
	failFast    bool
}

type nodeRuntime struct {
	node        Node
	index       int
	state       NodeState
	output      interface{}
	err         error
	attempts    int
	tolerated   bool
	fanOut      *fanOutRuntime
	depExpr     *Expression
	whenExpr    *Expression
	withParam   *Expression
	withLiteral []interface{}
}

type fanOutRuntime struct {
	expanded bool
	items    []*fanOutItem
}

type fanOutItem struct {
	index     int
	value     interface{}
	state     NodeState
	output    interface{}
	err       error
	attempts  int
	tolerated bool
}

type activeJob struct {
	id       uint64
	node     string
	item     int
	cancel   context.CancelFunc
	instance string
}

type jobCompletion struct {
	job      uint64
	node     string
	item     int
	success  bool
	canceled bool
	output   interface{}
	err      error
}

// Engine is a deterministic DAG state machine. It is safe to call Snapshot,
// State, Result, and other observation methods concurrently with Run.
type Engine struct {
	mu sync.Mutex

	workflow *Workflow
	executor Executor
	order    []string
	nodes    map[string]*nodeRuntime

	parallelism int
	failFast    bool

	running  bool
	runCtx   context.Context
	active   int
	jobs     map[uint64]*activeJob
	nextJob  uint64
	queue    []jobCompletion
	wake     chan struct{}
	terminal bool
	finalErr error
	aborted  bool
}

// New validates and constructs an engine. Executor may be nil only when the
// workflow can complete without executing a task. Common function signatures
// are accepted for convenience in addition to Executor.
func New(w *Workflow, executor interface{}, opts ...Option) (*Engine, error) {
	if err := Validate(w); err != nil {
		return nil, err
	}
	normalized, err := normalizedWorkflow(w)
	if err != nil {
		return nil, err
	}
	exec, err := normalizeExecutor(executor)
	if err != nil {
		return nil, err
	}
	resolved := engineOptionsResolved{
		parallelism: normalized.Parallelism,
		failFast:    normalized.FailFast,
	}
	for _, option := range opts {
		if option == nil {
			continue
		}
		options := engineOptions{}
		option(&options)
		if options.parallelism != nil {
			resolved.parallelism = *options.parallelism
		}
		if options.failFast != nil {
			resolved.failFast = *options.failFast
		}
	}
	if resolved.parallelism <= 0 {
		resolved.parallelism = len(normalized.Nodes)
		if resolved.parallelism == 0 {
			resolved.parallelism = 1
		}
	}

	order, err := TopologicalOrder(normalized)
	if err != nil {
		return nil, err
	}
	engine := &Engine{
		workflow:    normalized,
		executor:    exec,
		order:       order,
		nodes:       make(map[string]*nodeRuntime, len(normalized.Nodes)),
		parallelism: resolved.parallelism,
		failFast:    resolved.failFast,
		jobs:        make(map[uint64]*activeJob),
		wake:        make(chan struct{}, 1),
	}
	for i, node := range normalized.Nodes {
		runtime := &nodeRuntime{node: node, index: i, state: StatePending}
		if node.DependencyExpression != "" {
			runtime.depExpr, _ = ParseExpression(node.DependencyExpression)
		}
		if node.When != "" {
			runtime.whenExpr, _ = ParseExpression(node.When)
		}
		if node.WithParam != "" && !strings.HasPrefix(strings.TrimSpace(node.WithParam), "[") {
			runtime.withParam, _ = ParseExpression(node.WithParam)
		} else if strings.HasPrefix(strings.TrimSpace(node.WithParam), "[") {
			_ = jsonUnmarshalArray(node.WithParam, &runtime.withLiteral)
		}
		engine.nodes[node.Name] = runtime
	}
	return engine, nil
}

// NewEngine is an alias for New.
func NewEngine(w *Workflow, executor interface{}, opts ...Option) (*Engine, error) {
	return New(w, executor, opts...)
}

func normalizeExecutor(executor interface{}) (Executor, error) {
	switch value := executor.(type) {
	case nil:
		return nil, nil
	case Executor:
		return value, nil
	case ExecutorFunc:
		return value, nil
	case func(context.Context, Task) (interface{}, error):
		return ExecutorFunc(value), nil
	case func(context.Context, Task) error:
		return ExecutorFunc(func(ctx context.Context, task Task) (interface{}, error) {
			return nil, value(ctx, task)
		}), nil
	case func(Task) (interface{}, error):
		return ExecutorFunc(func(_ context.Context, task Task) (interface{}, error) {
			return value(task)
		}), nil
	case func(Task) error:
		return ExecutorFunc(func(_ context.Context, task Task) (interface{}, error) {
			return nil, value(task)
		}), nil
	default:
		return nil, fmt.Errorf("unsupported executor type %T", executor)
	}
}

// Run executes until the DAG reaches a terminal state, the context is
// canceled, or an unrecoverable scheduler error occurs. A failed DAG returns
// an *ExecutionError.
func (e *Engine) Run(ctx context.Context) error {
	if ctx == nil {
		ctx = context.Background()
	}
	e.mu.Lock()
	if e.running {
		e.mu.Unlock()
		return errors.New("workflow engine is already running")
	}
	if e.terminal {
		err := e.finalErr
		e.mu.Unlock()
		return err
	}
	e.running = true
	e.runCtx = ctx
	e.mu.Unlock()

	err := e.runLoop(ctx)

	e.mu.Lock()
	e.running = false
	e.runCtx = nil
	e.mu.Unlock()
	return err
}

func (e *Engine) runLoop(ctx context.Context) error {
	for {
		e.mu.Lock()
		if ctx.Err() != nil {
			e.cancelActiveLocked()
			err := ctx.Err()
			e.mu.Unlock()
			return err
		}
		if e.terminal {
			err := e.finalErr
			e.mu.Unlock()
			return err
		}
		e.scheduleLocked()
		if e.terminal {
			err := e.finalErr
			e.mu.Unlock()
			return err
		}
		if e.active == 0 {
			if e.allTerminalLocked() {
				e.finalizeLocked()
				err := e.finalErr
				e.mu.Unlock()
				return err
			}
			e.terminal = true
			e.finalErr = ErrDeadlock
			e.mu.Unlock()
			return ErrDeadlock
		}
		e.mu.Unlock()

		select {
		case <-ctx.Done():
			e.mu.Lock()
			e.cancelActiveLocked()
			err := ctx.Err()
			e.mu.Unlock()
			return err
		case <-e.wake:
			e.mu.Lock()
			queue := e.queue
			e.queue = nil
			for _, completion := range queue {
				if e.terminal {
					break
				}
				e.processCompletionLocked(completion)
			}
			e.mu.Unlock()
		}
	}
}

func (e *Engine) scheduleLocked() {
	for {
		progressed := false
		for _, name := range e.order {
			runtime := e.nodes[name]
			if runtime == nil {
				continue
			}
			switch runtime.state {
			case StateRunning:
				if runtime.fanOut != nil && runtime.fanOut.expanded {
					if e.dispatchFanOutLocked(runtime) {
						progressed = true
					}
					if e.reconcileFanOutLocked(runtime) {
						progressed = true
					}
				}
			case StatePending:
				if !e.dependenciesTerminalLocked(runtime.node) {
					continue
				}
				resolved, err := e.resolveGateLocked(runtime)
				if err != nil {
					e.failNodeLocked(runtime, err)
					progressed = true
					continue
				}
				switch resolved {
				case gateOmitted:
					runtime.state = StateOmitted
					runtime.err = errors.New("predecessor dependency condition was not satisfied")
					progressed = true
					continue
				case gateSkipped:
					runtime.state = StateSkipped
					progressed = true
					continue
				}

				if runtime.node.WithParam != "" {
					items, err := e.evaluateWithParamLocked(runtime)
					if err != nil {
						e.failNodeLocked(runtime, err)
						progressed = true
						continue
					}
					if len(items) == 0 {
						runtime.state = StateSkipped
						runtime.output = []interface{}{}
						progressed = true
						continue
					}
					runtime.fanOut = &fanOutRuntime{expanded: true, items: make([]*fanOutItem, len(items))}
					for i, item := range items {
						runtime.fanOut.items[i] = &fanOutItem{index: i, value: item, state: StatePending}
					}
					runtime.state = StateRunning
					progressed = true
					if e.dispatchFanOutLocked(runtime) {
						progressed = true
					}
					continue
				}

				if e.active >= e.parallelism {
					continue
				}
				e.launchNodeLocked(runtime)
				progressed = true
			}
		}
		if !progressed {
			return
		}
	}
}

type gateDecision int

const (
	gateReady gateDecision = iota
	gateSkipped
	gateOmitted
)

func (e *Engine) resolveGateLocked(runtime *nodeRuntime) (gateDecision, error) {
	node := runtime.node
	contextValues := e.evalContextForNodeLocked(runtime)

	if node.DependencyExpression != "" {
		if runtime.depExpr == nil {
			return gateOmitted, fmt.Errorf("invalid dependency expression for %s", node.Name)
		}
		value, err := runtime.depExpr.EvalBool(contextValues)
		if err != nil {
			return gateOmitted, fmt.Errorf("evaluate dependency expression for %s: %w", node.Name, err)
		}
		if !value {
			return gateOmitted, nil
		}
		for _, dep := range node.Dependencies {
			state := e.nodes[dep].state
			if state == StateFailed || state == StateOmitted {
				accepted, mentioned := acceptedDependencyStates(runtime.depExpr.root, dep)
				if !mentioned || !accepted[state] {
					// An OR over another branch must not turn an omitted or
					// failed predecessor into an accidental success. The
					// expression has to accept that exact state explicitly.
					return gateOmitted, nil
				}
			}
		}
	} else {
		for _, dep := range node.Dependencies {
			state := e.nodes[dep].state
			if state != StateSucceeded && state != StateSkipped {
				return gateOmitted, nil
			}
		}
	}

	if node.When != "" {
		if runtime.whenExpr == nil {
			return gateOmitted, fmt.Errorf("invalid when expression for %s", node.Name)
		}
		value, err := runtime.whenExpr.EvalBool(contextValues)
		if err != nil {
			return gateOmitted, fmt.Errorf("evaluate when expression for %s: %w", node.Name, err)
		}
		if !value {
			return gateSkipped, nil
		}
	}
	return gateReady, nil
}

func (e *Engine) dependenciesTerminalLocked(node Node) bool {
	for _, dep := range node.Dependencies {
		runtime := e.nodes[dep]
		if runtime == nil || !runtime.state.Terminal() {
			return false
		}
	}
	return true
}

func (e *Engine) evaluateWithParamLocked(runtime *nodeRuntime) ([]interface{}, error) {
	if runtime.withLiteral != nil {
		return append([]interface{}(nil), runtime.withLiteral...), nil
	}
	if runtime.withParam == nil {
		return nil, fmt.Errorf("invalid withParam expression for %s", runtime.node.Name)
	}
	value, err := runtime.withParam.Evaluate(e.evalContextForNodeLocked(runtime))
	if err != nil {
		return nil, fmt.Errorf("evaluate withParam for %s: %w", runtime.node.Name, err)
	}
	items, err := ListItems(value)
	if err != nil {
		return nil, fmt.Errorf("expand withParam for %s: %w", runtime.node.Name, err)
	}
	return items, nil
}

func (e *Engine) evalContextForNodeLocked(runtime *nodeRuntime) EvalContext {
	states := make(map[string]NodeState, len(e.nodes))
	outputs := make(map[string]interface{}, len(e.nodes))
	for name, runtime := range e.nodes {
		states[name] = runtime.state
		outputs[name] = runtime.output
	}
	nodeParameters := make(map[string]interface{}, len(runtime.node.Parameters)+len(runtime.node.Arguments))
	for key, value := range runtime.node.Parameters {
		nodeParameters[key] = value
	}
	for key, value := range runtime.node.Arguments {
		if _, exists := nodeParameters[key]; !exists {
			nodeParameters[key] = value
		}
	}
	return EvalContext{
		States:         states,
		Outputs:        outputs,
		Parameters:     e.workflow.Parameters,
		NodeParameters: nodeParameters,
	}
}

func (e *Engine) launchNodeLocked(runtime *nodeRuntime) {
	runtime.state = StateRunning
	runtime.err = nil
	e.launchJobLocked(runtime, -1)
}

func (e *Engine) launchFanOutItemLocked(runtime *nodeRuntime, item *fanOutItem) {
	item.state = StateRunning
	item.err = nil
	e.launchJobLocked(runtime, item.index)
}

func (e *Engine) launchJobLocked(runtime *nodeRuntime, itemIndex int) {
	if e.active >= e.parallelism || e.executor == nil {
		if e.executor == nil {
			err := fmt.Errorf("no executor configured for node %s", runtime.node.Name)
			if itemIndex >= 0 {
				item := runtime.fanOut.items[itemIndex]
				item.state = StateFailed
				item.err = err
				e.handleFanOutFailureLocked(runtime, item)
			} else {
				e.failNodeLocked(runtime, err)
			}
		}
		return
	}

	e.nextJob++
	id := e.nextJob
	jobContext, cancel := context.WithCancel(e.runCtx)
	instance := runtime.node.Name
	if itemIndex >= 0 {
		instance = fmt.Sprintf("%s[%d]", runtime.node.Name, itemIndex)
	}
	job := &activeJob{id: id, node: runtime.node.Name, item: itemIndex, cancel: cancel, instance: instance}
	e.jobs[id] = job
	e.active++

	task := e.taskLocked(runtime, itemIndex)
	policy := runtime.node.retryPolicy()
	go e.executeJob(jobContext, job, task, policy)
}

func (e *Engine) taskLocked(runtime *nodeRuntime, itemIndex int) Task {
	dependencyOutputs := make(map[string]interface{}, len(runtime.node.Dependencies))
	for _, dep := range runtime.node.Dependencies {
		if depRuntime := e.nodes[dep]; depRuntime != nil {
			dependencyOutputs[dep] = depRuntime.output
		}
	}
	outputs := make(map[string]interface{}, len(e.nodes))
	for name, nodeRuntime := range e.nodes {
		outputs[name] = nodeRuntime.output
	}
	parameters := make(map[string]interface{}, len(e.workflow.Parameters)+len(runtime.node.Parameters)+len(runtime.node.Arguments))
	for key, value := range e.workflow.Parameters {
		parameters[key] = value
	}
	for key, value := range runtime.node.Parameters {
		parameters[key] = value
	}
	for key, value := range runtime.node.Arguments {
		parameters[key] = value
	}

	task := Task{
		WorkflowName:      e.workflow.Name,
		Name:              runtime.node.Name,
		NodeName:          runtime.node.Name,
		InstanceName:      runtime.node.Name,
		Node:              runtime.node,
		Index:             -1,
		ItemIndex:         -1,
		Attempt:           1,
		MaxAttempts:       runtime.node.retryPolicy().maxAttempts(),
		DependencyOutputs: dependencyOutputs,
		Outputs:           outputs,
		Parameters:        parameters,
	}
	if itemIndex >= 0 {
		item := runtime.fanOut.items[itemIndex]
		task.InstanceName = fmt.Sprintf("%s[%d]", runtime.node.Name, itemIndex)
		task.Item = item.value
		task.Value = item.value
		task.ItemIndex = itemIndex
		task.Index = itemIndex
		task.ItemCount = len(runtime.fanOut.items)
		task.Attempt = beginningAttempt(item.attempts, task.MaxAttempts)
	} else {
		task.Attempt = beginningAttempt(runtime.attempts, task.MaxAttempts)
	}
	return task
}

func beginningAttempt(previousAttempts, maxAttempts int) int {
	if previousAttempts <= 0 {
		return 1
	}
	if previousAttempts >= maxAttempts {
		// A checkpoint may have captured an in-flight attempt. Do not strand
		// that task because the serialized retry budget was already consumed.
		return 1
	}
	return previousAttempts + 1
}

func (e *Engine) executeJob(ctx context.Context, job *activeJob, task Task, policy *RetryPolicy) {
	completion := jobCompletion{job: job.id, node: job.node, item: job.item}
	attempt := task.Attempt
	maxAttempts := task.MaxAttempts
	for {
		task.Attempt = attempt
		e.recordAttempt(job.node, job.item, attempt)
		output, err := e.executeOnce(ctx, task)
		if err == nil {
			completion.success = true
			completion.output = output
			e.complete(completion)
			return
		}
		if ctx.Err() != nil {
			completion.canceled = true
			completion.err = ctx.Err()
			e.complete(completion)
			return
		}
		completion.err = err
		if attempt >= maxAttempts {
			e.complete(completion)
			return
		}
		delay := policy.delayAfter(attempt)
		if delay > 0 {
			timer := time.NewTimer(delay)
			select {
			case <-ctx.Done():
				if !timer.Stop() {
					<-timer.C
				}
				completion.canceled = true
				completion.err = ctx.Err()
				e.complete(completion)
				return
			case <-timer.C:
			}
		}
		attempt++
	}
}

func (e *Engine) executeOnce(ctx context.Context, task Task) (output interface{}, err error) {
	defer func() {
		if recovered := recover(); recovered != nil {
			err = fmt.Errorf("executor panic: %v", recovered)
		}
	}()
	return e.executor.Execute(ctx, task)
}

func (e *Engine) recordAttempt(node string, item, attempt int) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.terminal {
		return
	}
	runtime := e.nodes[node]
	if runtime == nil {
		return
	}
	if item >= 0 && runtime.fanOut != nil && item < len(runtime.fanOut.items) {
		runtime.fanOut.items[item].attempts = attempt
		return
	}
	runtime.attempts = attempt
}

func (e *Engine) complete(completion jobCompletion) {
	e.mu.Lock()
	if !e.terminal {
		e.queue = append(e.queue, completion)
	}
	e.mu.Unlock()
	select {
	case e.wake <- struct{}{}:
	default:
	}
}

func (e *Engine) processCompletionLocked(completion jobCompletion) {
	job, exists := e.jobs[completion.job]
	if !exists {
		return
	}
	delete(e.jobs, completion.job)
	job.cancel()
	if e.active > 0 {
		e.active--
	}
	runtime := e.nodes[completion.node]
	if runtime == nil {
		return
	}
	if completion.canceled {
		return
	}
	if completion.item >= 0 {
		if runtime.fanOut == nil || completion.item >= len(runtime.fanOut.items) {
			return
		}
		item := runtime.fanOut.items[completion.item]
		if item.state != StateRunning {
			return
		}
		if completion.success {
			item.state = StateSucceeded
			item.output = completion.output
			return
		}
		if runtime.node.ContinueOn.toleratesFailure() {
			item.state = StateSucceeded
			item.output = completion.output
			item.err = completion.err
			item.tolerated = true
			runtime.tolerated = true
			return
		}
		item.state = StateFailed
		item.err = completion.err
		e.handleFanOutFailureLocked(runtime, item)
		return
	}

	if runtime.state != StateRunning {
		return
	}
	if completion.success {
		runtime.state = StateSucceeded
		runtime.output = completion.output
		return
	}
	if runtime.node.ContinueOn.toleratesFailure() {
		runtime.state = StateSucceeded
		runtime.output = completion.output
		runtime.err = completion.err
		runtime.tolerated = true
		return
	}
	e.failNodeLocked(runtime, completion.err)
}

func (e *Engine) dispatchFanOutLocked(runtime *nodeRuntime) bool {
	if runtime.fanOut == nil || !runtime.fanOut.expanded || runtime.state != StateRunning {
		return false
	}
	progressed := false
	for _, item := range runtime.fanOut.items {
		if e.active >= e.parallelism {
			break
		}
		if item.state != StatePending {
			continue
		}
		e.launchFanOutItemLocked(runtime, item)
		progressed = true
	}
	return progressed
}

func (e *Engine) reconcileFanOutLocked(runtime *nodeRuntime) bool {
	if runtime.fanOut == nil || !runtime.fanOut.expanded || runtime.state != StateRunning {
		return false
	}
	for _, item := range runtime.fanOut.items {
		if item.state == StatePending || item.state == StateRunning {
			return false
		}
	}
	outputs := make([]interface{}, len(runtime.fanOut.items))
	failedItem := false
	for i, item := range runtime.fanOut.items {
		outputs[i] = item.output
		if item.state == StateFailed {
			failedItem = true
		}
	}
	runtime.output = outputs
	if failedItem {
		runtime.state = StateFailed
		if runtime.err == nil {
			runtime.err = errors.New("one or more fan-out instances failed")
		}
		if e.failFast {
			e.triggerFailFastLocked(runtime.node.Name)
		}
	} else {
		runtime.state = StateSucceeded
	}
	return true
}

func (e *Engine) handleFanOutFailureLocked(runtime *nodeRuntime, item *fanOutItem) {
	if runtime.state != StateRunning {
		return
	}
	runtime.state = StateFailed
	runtime.err = item.err
	for _, sibling := range runtime.fanOut.items {
		if sibling.state == StatePending {
			sibling.state = StateOmitted
		}
	}
	if e.failFast {
		e.triggerFailFastLocked(runtime.node.Name)
	}
}

func (e *Engine) failNodeLocked(runtime *nodeRuntime, err error) {
	if runtime.state.Terminal() {
		return
	}
	runtime.state = StateFailed
	runtime.err = err
	if e.failFast {
		e.triggerFailFastLocked(runtime.node.Name)
	}
}

func (e *Engine) triggerFailFastLocked(failedNode string) {
	if e.aborted {
		return
	}
	e.aborted = true
	for _, name := range e.order {
		runtime := e.nodes[name]
		if runtime == nil {
			continue
		}
		switch runtime.state {
		case StatePending:
			runtime.state = StateOmitted
			if runtime.err == nil {
				runtime.err = fmt.Errorf("omitted by failFast after %s failed", failedNode)
			}
		case StateRunning:
			if name == failedNode {
				continue
			}
			runtime.state = StateOmitted
			if runtime.err == nil {
				runtime.err = fmt.Errorf("canceled by failFast after %s failed", failedNode)
			}
			if runtime.fanOut != nil {
				for _, item := range runtime.fanOut.items {
					if item.state == StatePending || item.state == StateRunning {
						item.state = StateOmitted
					}
				}
			}
		}
		if runtime.fanOut != nil {
			for _, item := range runtime.fanOut.items {
				if item.state == StatePending || item.state == StateRunning {
					item.state = StateOmitted
				}
			}
		}
	}
	for _, job := range e.jobs {
		job.cancel()
	}
	e.terminal = true
	e.finalizeFailureLocked()
}

func (e *Engine) cancelActiveLocked() {
	for _, job := range e.jobs {
		job.cancel()
	}
}

func (e *Engine) allTerminalLocked() bool {
	for _, name := range e.order {
		runtime := e.nodes[name]
		if runtime == nil || !runtime.state.Terminal() {
			return false
		}
		if runtime.fanOut != nil {
			for _, item := range runtime.fanOut.items {
				if !item.state.Terminal() {
					return false
				}
			}
		}
	}
	return true
}

func (e *Engine) finalizeLocked() {
	failed := make([]string, 0)
	for _, name := range e.order {
		if runtime := e.nodes[name]; runtime != nil && runtime.state == StateFailed {
			failed = append(failed, name)
		}
	}
	e.terminal = true
	if len(failed) > 0 {
		e.finalErr = &ExecutionError{Failed: failed, Aborted: e.aborted}
	} else {
		e.finalErr = nil
	}
}

func (e *Engine) finalizeFailureLocked() {
	failed := make([]string, 0)
	for _, name := range e.order {
		if runtime := e.nodes[name]; runtime != nil && runtime.state == StateFailed {
			failed = append(failed, name)
		}
	}
	if len(failed) == 0 {
		e.finalErr = nil
		return
	}
	sort.Strings(failed)
	e.finalErr = &ExecutionError{Failed: failed, Aborted: e.aborted}
}

// State returns the current node state, or an empty state for an unknown node.
func (e *Engine) State(name string) NodeState {
	e.mu.Lock()
	defer e.mu.Unlock()
	if runtime := e.nodes[name]; runtime != nil {
		return runtime.state
	}
	return ""
}

// GetState returns a node state and whether the node exists.
func (e *Engine) GetState(name string) (NodeState, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	runtime := e.nodes[name]
	if runtime == nil {
		return "", false
	}
	return runtime.state, true
}

// NodeState is an alias for State.
func (e *Engine) NodeState(name string) NodeState {
	return e.State(name)
}

// States returns a copy of all externally visible node states.
func (e *Engine) States() map[string]NodeState {
	e.mu.Lock()
	defer e.mu.Unlock()
	states := make(map[string]NodeState, len(e.nodes))
	for name, runtime := range e.nodes {
		states[name] = runtime.state
	}
	return states
}

// IsTerminal reports whether the whole DAG has reached a final state.
func (e *Engine) IsTerminal() bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.terminal
}

// Aborted reports whether failFast stopped this execution.
func (e *Engine) Aborted() bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.aborted
}

// FinalError returns the terminal execution error, if any.
func (e *Engine) FinalError() error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.finalErr
}

// Parallelism returns the effective global task concurrency limit.
func (e *Engine) Parallelism() int {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.parallelism
}

// Result returns a stable copy of one node result.
func (e *Engine) Result(name string) (NodeResult, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	runtime := e.nodes[name]
	if runtime == nil {
		return NodeResult{}, false
	}
	return buildResult(runtime), true
}

// Results returns node results in deterministic topological order.
func (e *Engine) Results() []NodeResult {
	e.mu.Lock()
	defer e.mu.Unlock()
	results := make([]NodeResult, 0, len(e.order))
	for _, name := range e.order {
		if runtime := e.nodes[name]; runtime != nil {
			results = append(results, buildResult(runtime))
		}
	}
	return results
}

func buildResult(runtime *nodeRuntime) NodeResult {
	result := NodeResult{
		Name:             runtime.node.Name,
		State:            runtime.state,
		Output:           runtime.output,
		Attempts:         runtime.attempts,
		ToleratedFailure: runtime.tolerated,
	}
	if runtime.err != nil {
		result.Error = runtime.err.Error()
	}
	if runtime.fanOut != nil {
		result.FanOut = make([]FanOutResult, len(runtime.fanOut.items))
		for i, item := range runtime.fanOut.items {
			itemResult := FanOutResult{
				Index:            item.index,
				Item:             item.value,
				State:            item.state,
				Output:           item.output,
				Attempts:         item.attempts,
				ToleratedFailure: item.tolerated,
			}
			if item.err != nil {
				itemResult.Error = item.err.Error()
			}
			result.FanOut[i] = itemResult
			result.Attempts += item.attempts
		}
	}
	return result
}

func jsonUnmarshalArray(text string, target *[]interface{}) error {
	value := []interface{}{}
	if err := json.Unmarshal([]byte(text), &value); err != nil {
		return err
	}
	*target = value
	return nil
}
