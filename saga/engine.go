package saga

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"time"
)

// SagaID uniquely identifies one saga instance.
type SagaID string

// StepID uniquely identifies a step within a saga definition.
type StepID string

// Status is the saga instance state exposed to embedders.
type Status string

const (
	// StatusRunning means forward DAG execution is in progress.
	StatusRunning Status = "RUNNING"
	// StatusCompensating means rollback compensation is in progress.
	StatusCompensating Status = "COMPENSATING"
	// StatusCompleted is the terminal success state.
	StatusCompleted Status = "COMPLETED"
	// StatusCompensated is the terminal rollback state.
	StatusCompensated Status = "COMPENSATED"
)

// ErrOutcomeUnknown may be returned by an action when the call's outcome is
// ambiguous (e.g. the remote transaction may have committed but the response
// was lost). The engine treats such a failure as uncertain: the step is
// retried with the same idempotency key during forward recovery, and its
// compensation is included in the rollback set when a saga aborts.
var ErrOutcomeUnknown = errors.New("saga: action outcome unknown; idempotent replay required")

// ActionContext is passed to every forward/compensation action.
type ActionContext struct {
	context.Context
	// SagaID is the saga instance ID.
	SagaID SagaID
	// StepID is the DAG step being executed.
	StepID StepID
	// Phase is PhaseForward or PhaseCompensate.
	Phase Phase
	// Attempt is the 1-based attempt number for this phase.
	Attempt int
	// IdemKey is the deterministic key for (SagaID, StepID, Phase).
	IdemKey string
}

// Action performs one forward or compensation operation. Actions MUST be
// idempotent with respect to ActionContext.IdemKey: the same key is reused
// across retries and crash replays.
type Action func(ctx *ActionContext) error

// Handlers bundles the actions of one step.
type Handlers struct {
	// Forward is required for every step.
	Forward Action
	// Compensate is required for KindCompensatable steps. It must be safe to
	// invoke repeatedly with the same IdemKey.
	Compensate Action
}

// Hooks are optional observability/crash-injection callbacks. Every hook runs
// on the engine coordinator goroutine at a precise WAL boundary, so a panic
// here simulates an orchestrator crash at that point.
type Hooks struct {
	// BeforeForwardAction runs after STEP_STARTED is durable and before the
	// forward action is invoked.
	BeforeForwardAction func(sagaID SagaID, stepID StepID, phase Phase, attempt int, idemKey string)
	// AfterForwardAction runs after the forward action returned and before
	// STEP_SUCCEEDED/STEP_FAILED is written.
	AfterForwardAction func(sagaID SagaID, stepID StepID, attempt int, idemKey string, actionErr error)
	// BeforeCompensateAction runs after the compensation STEP_STARTED record
	// is durable and before the compensation action is invoked.
	BeforeCompensateAction func(sagaID SagaID, stepID StepID, phase Phase, attempt int, idemKey string)
	// AfterCompensateAction runs after the compensation action returned and
	// before its terminal record is written.
	AfterCompensateAction func(sagaID SagaID, stepID StepID, attempt int, idemKey string, actionErr error)
}

func (h *Hooks) beforeForward(sagaID SagaID, stepID StepID, phase Phase, attempt int, key string) {
	if h != nil && h.BeforeForwardAction != nil {
		h.BeforeForwardAction(sagaID, stepID, phase, attempt, key)
	}
}

func (h *Hooks) afterForward(sagaID SagaID, stepID StepID, attempt int, key string, actionErr error) {
	if h != nil && h.AfterForwardAction != nil {
		h.AfterForwardAction(sagaID, stepID, attempt, key, actionErr)
	}
}

func (h *Hooks) beforeCompensate(sagaID SagaID, stepID StepID, phase Phase, attempt int, key string) {
	if h != nil && h.BeforeCompensateAction != nil {
		h.BeforeCompensateAction(sagaID, stepID, phase, attempt, key)
	}
}

func (h *Hooks) afterCompensate(sagaID SagaID, stepID StepID, attempt int, key string, actionErr error) {
	if h != nil && h.AfterCompensateAction != nil {
		h.AfterCompensateAction(sagaID, stepID, attempt, key, actionErr)
	}
}

// Config configures an Engine for one saga instance. A new Engine must be
// created after an orchestrator crash; the same ExecutionLog is reopened and
// Run rebuilds the state machine from it.
type Config struct {
	// SagaID identifies the saga instance.
	SagaID SagaID
	// Graph is the validated DAG definition.
	Graph *Graph
	// Handlers maps every step ID to its actions. Compensatable steps need
	// both Forward and Compensate.
	Handlers map[StepID]Handlers
	// Log is the persistent Saga Execution Log.
	Log ExecutionLog
	// Hooks is optional.
	Hooks *Hooks
	// RetryBackoff is the delay between retry attempts for Retriable forward
	// steps and for compensation actions. Zero means immediate retry.
	RetryBackoff time.Duration
}

// stepState is the reconstructed/in-memory state of one step phase.
type stepState int

const (
	statePending stepState = iota
	// stateStarted: STEP_STARTED logged without a terminal record (crash or
	// intent written); the action must be re-driven with the same key.
	stateStarted
	stateSucceeded
	// stateFailed: definitive failure (the action reported a business error).
	stateFailed
	// stateUncertain: terminal STEP_FAILED marked uncertain (cancel/timeout/
	// ErrOutcomeUnknown); the remote effect may have happened.
	stateUncertain
)

type runtimeStep struct {
	def *Step

	fwd       stepState
	comp      stepState
	fwdTry    int
	compTry   int
	fwdErr    string
	compErr   string
	nextRetry time.Time
	busy      bool
}

// Engine is the persistent Saga state machine for one saga instance. It is not
// safe to run the same Engine concurrently; recovery after a crash uses a
// fresh Engine on the same log.
type Engine struct {
	cfg     Config
	hooks   *Hooks
	backoff time.Duration
	sagaID  SagaID
	graph   *Graph
	log     ExecutionLog

	statusMu sync.RWMutex
	status   Status

	nodes map[StepID]*runtimeStep
	order []*runtimeStep
	seq   uint64

	phase          string // "forward" | "compensating"
	haveStart      bool
	haveCompMarker bool
	terminal       Status // "" until a terminal marker is replayed/written
}

const (
	phaseForward      = "forward"
	phaseCompensating = "compensating"
)

// NewEngine validates the configuration and constructs an engine. The log is
// not read until Run, so construction itself has no side effects.
func NewEngine(cfg Config) (*Engine, error) {
	if cfg.SagaID == "" {
		return nil, errors.New("saga: Config.SagaID is required")
	}
	if cfg.Graph == nil {
		return nil, errors.New("saga: Config.Graph is required")
	}
	if cfg.Log == nil {
		return nil, errors.New("saga: Config.Log is required")
	}
	if cfg.Handlers == nil {
		return nil, errors.New("saga: Config.Handlers is required")
	}
	for _, step := range cfg.Graph.Steps() {
		handlers, ok := cfg.Handlers[step.ID]
		if !ok || handlers.Forward == nil {
			return nil, fmt.Errorf("saga: missing forward handler for step %q", step.ID)
		}
		if step.Kind == KindCompensatable && handlers.Compensate == nil {
			return nil, fmt.Errorf("saga: Compensatable step %q requires a compensation handler", step.ID)
		}
	}
	return &Engine{
		cfg:     cfg,
		hooks:   cfg.Hooks,
		backoff: cfg.RetryBackoff,
		sagaID:  cfg.SagaID,
		graph:   cfg.Graph,
		log:     cfg.Log,
		status:  StatusRunning,
	}, nil
}

// Status returns the current saga status. After Run returns it is one of
// StatusCompleted or StatusCompensated on successful convergence.
func (e *Engine) Status() Status {
	e.statusMu.RLock()
	defer e.statusMu.RUnlock()
	return e.status
}

func (e *Engine) setStatus(status Status) {
	e.statusMu.Lock()
	e.status = status
	e.statusMu.Unlock()
}

// StepSnapshot is a point-in-time view of one step's state.
type StepSnapshot struct {
	ID            StepID
	Kind          Kind
	Forward       string
	Compensate    string
	ForwardTry    int
	CompensateTry int
}

// Snapshot returns a copy of the reconstructed step states.
func (e *Engine) Snapshot() map[StepID]StepSnapshot {
	out := make(map[StepID]StepSnapshot, len(e.nodes))
	for id, rt := range e.nodes {
		out[id] = StepSnapshot{
			ID:            id,
			Kind:          rt.def.Kind,
			Forward:       stepStateName(rt.fwd),
			Compensate:    stepStateName(rt.comp),
			ForwardTry:    rt.fwdTry,
			CompensateTry: rt.compTry,
		}
	}
	return out
}

func stepStateName(state stepState) string {
	switch state {
	case stateStarted:
		return "STARTED"
	case stateSucceeded:
		return "SUCCEEDED"
	case stateFailed:
		return "FAILED"
	case stateUncertain:
		return "UNCERTAIN"
	default:
		return "PENDING"
	}
}

// Run rebuilds the state machine from the execution log and drives it to a
// terminal state. It returns the terminal status (StatusCompleted or
// StatusCompensated) and a non-nil error only for infrastructure failures or
// parent context cancellation. Calling Run on an already-terminal saga is an
// idempotent no-op that replays the terminal marker.
func (e *Engine) Run(ctx context.Context) (Status, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := e.rebuild(); err != nil {
		return "", err
	}
	if e.terminal != "" {
		e.setStatus(e.terminal)
		return e.terminal, nil
	}

	if !e.haveStart {
		if err := e.append(Record{Type: RecSagaStarted, SagaID: e.sagaID}); err != nil {
			return "", err
		}
		e.haveStart = true
	}

	for {
		if e.phase == phaseCompensating {
			e.setStatus(StatusCompensating)
			if !e.haveCompMarker {
				if err := e.append(Record{Type: RecSagaCompensating, SagaID: e.sagaID}); err != nil {
					return e.Status(), err
				}
				e.haveCompMarker = true
			}
			if err := e.runCompensation(ctx); err != nil {
				return e.Status(), err
			}
			e.setStatus(StatusCompensated)
			return StatusCompensated, nil
		}

		outcome, err := e.runForward(ctx)
		if err != nil {
			return e.Status(), err
		}
		switch outcome {
		case forwardDone:
			if err := e.append(Record{Type: RecSagaCompleted, SagaID: e.sagaID}); err != nil {
				return e.Status(), err
			}
			e.setStatus(StatusCompleted)
			return StatusCompleted, nil
		case forwardRollback:
			// Transition to the compensation phase; the SAGA_COMPENSATING
			// marker is written by the compensation branch above.
			e.phase = phaseCompensating
			e.setStatus(StatusCompensating)
		}
	}
}

// rebuild replays the whole log for this saga and reconstructs the in-memory
// state machine. Any trailing truncated record is already ignored by FileLog.
func (e *Engine) rebuild() error {
	records, err := e.log.Records()
	if err != nil {
		return fmt.Errorf("saga: read execution log: %w", err)
	}

	e.nodes = make(map[StepID]*runtimeStep, len(e.graph.Order()))
	e.order = make([]*runtimeStep, 0, len(e.graph.Order()))
	for _, id := range e.graph.Order() {
		def, ok := e.graph.Step(id)
		if !ok {
			return fmt.Errorf("saga: graph order contains unknown step %q", id)
		}
		rt := &runtimeStep{def: def}
		e.nodes[id] = rt
		e.order = append(e.order, rt)
	}

	e.seq = 0
	e.phase = phaseForward
	e.haveStart = false
	e.haveCompMarker = false
	e.terminal = ""

	for _, record := range records {
		if record.Seq > e.seq {
			e.seq = record.Seq
		}
		if record.SagaID != e.sagaID {
			continue
		}
		switch record.Type {
		case RecSagaStarted:
			e.haveStart = true
		case RecSagaCompensating:
			e.phase = phaseCompensating
			e.haveCompMarker = true
		case RecSagaCompleted:
			e.terminal = StatusCompleted
		case RecSagaCompensated:
			e.terminal = StatusCompensated
		case RecStepStarted:
			rt := e.nodes[record.StepID]
			if rt == nil {
				continue
			}
			if record.Phase == PhaseCompensate {
				e.phase = phaseCompensating
				rt.comp = stateStarted
				if record.Attempt > rt.compTry {
					rt.compTry = record.Attempt
				}
			} else {
				rt.fwd = stateStarted
				if record.Attempt > rt.fwdTry {
					rt.fwdTry = record.Attempt
				}
			}
		case RecStepSucceeded:
			rt := e.nodes[record.StepID]
			if rt == nil {
				continue
			}
			if record.Phase == PhaseCompensate {
				e.phase = phaseCompensating
				rt.comp = stateSucceeded
			} else {
				rt.fwd = stateSucceeded
			}
		case RecStepFailed:
			rt := e.nodes[record.StepID]
			if rt == nil {
				continue
			}
			state := stateFailed
			if record.Uncertain {
				state = stateUncertain
			}
			if record.Phase == PhaseCompensate {
				e.phase = phaseCompensating
				rt.comp = state
				rt.compErr = record.Error
				if record.Attempt > rt.compTry {
					rt.compTry = record.Attempt
				}
			} else {
				rt.fwd = state
				rt.fwdErr = record.Error
				if record.Attempt > rt.fwdTry {
					rt.fwdTry = record.Attempt
				}
			}
		}
	}
	return nil
}

func (e *Engine) append(record Record) error {
	e.seq++
	record.Seq = e.seq
	if record.Timestamp.IsZero() {
		record.Timestamp = time.Now().UTC()
	}
	if err := e.log.Append(record); err != nil {
		return fmt.Errorf("saga: append %s (saga=%s step=%s): %w", record.Type, e.sagaID, record.StepID, err)
	}
	return nil
}

// ---------------------------------------------------------------------------
// Forward DAG scheduling
// ---------------------------------------------------------------------------

type forwardOutcome int

const (
	forwardDone forwardOutcome = iota
	forwardRollback
)

type forwardResult struct {
	stepID  StepID
	attempt int
	err     error
}

// runForward drives the DAG with dynamic readiness and bounded concurrency
// (one goroutine per in-flight step). The coordinator alone mutates runtime
// state and appends records, which keeps the WAL ordering deterministic.
//
// On the first definitive pre-pivot failure it cancels the run context, stops
// launching new steps and drains every in-flight branch to its terminal
// record before returning forwardRollback. This is what prevents a forward
// action and its compensation from running concurrently.
func (e *Engine) runForward(parent context.Context) (forwardOutcome, error) {
	ctx, cancel := context.WithCancel(parent)
	defer cancel()

	results := make(chan forwardResult, len(e.order)+1)
	inFlight := 0
	abort := false
	shuttingDown := false
	var fatal error

	// A recovered log may already contain the definitive failure that triggered
	// the rollback (crash between STEP_FAILED and SAGA_COMPENSATING).
	for _, rt := range e.order {
		if rt.fwd == stateFailed && rt.def.Kind != KindRetriable && !e.pivotCrossed() {
			abort = true
			break
		}
	}
	if err := parent.Err(); err != nil {
		return forwardDone, err
	}

	for fatal == nil {
		if parent.Err() != nil && !shuttingDown {
			// Caller requested shutdown: stop launching, cancel in-flight
			// actions and drain their terminal records before returning.
			shuttingDown = true
			cancel()
			for inFlight > 0 {
				result := <-results
				inFlight--
				if err := e.handleForwardResult(result, &abort, cancel); err != nil {
					return forwardDone, err
				}
			}
			return forwardDone, parent.Err()
		}

		if !abort && !shuttingDown {
			for _, rt := range e.order {
				if !e.forwardRunnable(rt) {
					continue
				}
				if err := e.launchForward(ctx, rt, results); err != nil {
					fatal = err
					cancel()
					break
				}
				inFlight++
			}
		}

		if fatal != nil {
			for inFlight > 0 {
				result := <-results
				inFlight--
				if err := e.handleForwardResult(result, &abort, cancel); err != nil && fatal == nil {
					fatal = err
				}
			}
			return forwardDone, fatal
		}

		if inFlight == 0 {
			if abort {
				return forwardRollback, nil
			}
			if e.allForwardSucceeded() {
				return forwardDone, nil
			}
			if wait := e.nextRetryWait(); wait > 0 {
				timer := time.NewTimer(wait)
				select {
				case <-timer.C:
					continue
				case <-parent.Done():
					timer.Stop()
					return forwardDone, parent.Err()
				}
			}
			return forwardDone, fmt.Errorf("saga: forward scheduler stalled with unfinished steps")
		}

		select {
		case result := <-results:
			inFlight--
			if err := e.handleForwardResult(result, &abort, cancel); err != nil {
				fatal = err
				cancel()
			}
		case <-parent.Done():
			shuttingDown = true
			cancel()
			for inFlight > 0 {
				result := <-results
				inFlight--
				if err := e.handleForwardResult(result, &abort, cancel); err != nil {
					return forwardDone, err
				}
			}
			return forwardDone, parent.Err()
		}
	}

	return forwardDone, fatal
}

func (e *Engine) forwardRunnable(rt *runtimeStep) bool {
	if rt.busy {
		return false
	}
	switch rt.fwd {
	case stateSucceeded:
		return false
	case stateStarted:
		// Intent without terminal record (crash recovery): re-drive with the
		// same deterministic key so the downstream dedup resolves ambiguity.
		return true
	case stateUncertain:
		return e.retryDue(rt)
	case stateFailed:
		if rt.def.Kind == KindRetriable {
			return e.retryDue(rt)
		}
		// After the pivot is crossed the no-return rule forces forward retry
		// even for a step that would normally trigger compensation.
		if e.pivotCrossed() {
			return e.retryDue(rt)
		}
		return false
	case statePending:
		for _, depID := range rt.def.DependsOn {
			dep := e.nodes[depID]
			if dep == nil || dep.fwd != stateSucceeded {
				return false
			}
		}
		return true
	default:
		return false
	}
}

func (e *Engine) retryDue(rt *runtimeStep) bool {
	if e.backoff <= 0 {
		return true
	}
	return !time.Now().Before(rt.nextRetry)
}

func (e *Engine) nextRetryWait() time.Duration {
	var wait time.Duration
	for _, rt := range e.order {
		if rt.busy {
			continue
		}
		if rt.fwd != stateFailed && rt.fwd != stateUncertain {
			continue
		}
		if rt.def.Kind != KindRetriable && !e.pivotCrossed() {
			continue
		}
		if e.backoff <= 0 {
			return 0
		}
		remaining := time.Until(rt.nextRetry)
		if remaining > 0 && (wait == 0 || remaining < wait) {
			wait = remaining
		}
	}
	return wait
}

func (e *Engine) allForwardSucceeded() bool {
	for _, rt := range e.order {
		if rt.fwd != stateSucceeded {
			return false
		}
	}
	return true
}

// pivotCrossed reports whether a Pivot has committed successfully durably.
func (e *Engine) pivotCrossed() bool {
	for _, rt := range e.order {
		if rt.def.Kind == KindPivot && rt.fwd == stateSucceeded {
			return true
		}
	}
	return false
}

func (e *Engine) launchForward(ctx context.Context, rt *runtimeStep, results chan<- forwardResult) error {
	rt.fwdTry++
	attempt := rt.fwdTry
	key := IdempotencyKey(e.sagaID, rt.def.ID, PhaseForward)

	if err := e.append(Record{
		Type:    RecStepStarted,
		SagaID:  e.sagaID,
		StepID:  rt.def.ID,
		Phase:   PhaseForward,
		Attempt: attempt,
		IdemKey: key,
	}); err != nil {
		return err
	}

	rt.fwd = stateStarted
	rt.busy = true
	e.hooks.beforeForward(e.sagaID, rt.def.ID, PhaseForward, attempt, key)

	action := e.cfg.Handlers[rt.def.ID].Forward
	actionCtx := &ActionContext{
		Context: ctx,
		SagaID:  e.sagaID,
		StepID:  rt.def.ID,
		Phase:   PhaseForward,
		Attempt: attempt,
		IdemKey: key,
	}
	go func() {
		err := action(actionCtx)
		results <- forwardResult{stepID: rt.def.ID, attempt: attempt, err: err}
	}()
	return nil
}

func (e *Engine) handleForwardResult(result forwardResult, abort *bool, cancel context.CancelFunc) error {
	rt := e.nodes[result.stepID]
	if rt == nil {
		return fmt.Errorf("saga: result for unknown step %q", result.stepID)
	}
	rt.busy = false
	key := IdempotencyKey(e.sagaID, result.stepID, PhaseForward)

	if result.err == nil {
		if err := e.append(Record{
			Type:    RecStepSucceeded,
			SagaID:  e.sagaID,
			StepID:  result.stepID,
			Phase:   PhaseForward,
			Attempt: result.attempt,
			IdemKey: key,
		}); err != nil {
			return err
		}
		rt.fwd = stateSucceeded
		rt.fwdErr = ""
		rt.nextRetry = time.Time{}
		return nil
	}

	uncertain := isAmbiguousError(result.err)
	if err := e.append(Record{
		Type:      RecStepFailed,
		SagaID:    e.sagaID,
		StepID:    result.stepID,
		Phase:     PhaseForward,
		Attempt:   result.attempt,
		IdemKey:   key,
		Error:     result.err.Error(),
		Uncertain: uncertain,
	}); err != nil {
		return err
	}
	if uncertain {
		rt.fwd = stateUncertain
	} else {
		rt.fwd = stateFailed
	}
	rt.fwdErr = result.err.Error()
	rt.nextRetry = time.Now().Add(e.backoff)

	// Retriable steps (and any forward step after the pivot) only advance.
	if rt.def.Kind == KindRetriable || e.pivotCrossed() {
		return nil
	}

	// First definitive pre-pivot failure of a Compensatable/Pivot step:
	// cancel every still-running sibling and drain before compensating.
	if !*abort {
		*abort = true
		// Persist the rollback decision BEFORE cancelling/draining so that a
		// crash anywhere afterwards recovers directly into compensation.
		if err := e.markCompensating(); err != nil {
			return err
		}
		cancel()
	}
	return nil
}

// markCompensating durably records the transition into the compensation phase.
func (e *Engine) markCompensating() error {
	if e.haveCompMarker {
		e.phase = phaseCompensating
		return nil
	}
	if err := e.append(Record{Type: RecSagaCompensating, SagaID: e.sagaID}); err != nil {
		return err
	}
	e.haveCompMarker = true
	e.phase = phaseCompensating
	return nil
}

func isAmbiguousError(err error) bool {
	return errors.Is(err, context.Canceled) ||
		errors.Is(err, context.DeadlineExceeded) ||
		errors.Is(err, ErrOutcomeUnknown)
}

// ---------------------------------------------------------------------------
// Reverse-topological compensation
// ---------------------------------------------------------------------------

// runCompensation executes compensation strictly in reverse topological order.
// The todo list is rebuilt on every pass so that crash-recovered or retried
// steps resume in the same global order: a step already compensated is
// skipped, and the remaining sequence is still a valid reverse topo order.
func (e *Engine) runCompensation(ctx context.Context) error {
	for {
		todo := make([]*runtimeStep, 0)
		for i := len(e.order) - 1; i >= 0; i-- {
			rt := e.order[i]
			if rt.def.Kind != KindCompensatable {
				continue
			}
			if !e.compensationRequired(rt) {
				continue
			}
			todo = append(todo, rt)
		}

		if len(todo) == 0 {
			return e.append(Record{Type: RecSagaCompensated, SagaID: e.sagaID})
		}

		for _, rt := range todo {
			if rt.comp == stateSucceeded {
				continue
			}
			if err := e.runCompensationOne(ctx, rt); err != nil {
				return err
			}
		}
	}
}

// compensationRequired decides whether a Compensatable step needs its
// compensation action. Steps whose forward never started or definitively
// failed are excluded; succeeded and started/uncertain (ambiguous) steps are
// compensated safely because compensators are idempotent no-ops when the
// forward effect never committed.
func (e *Engine) compensationRequired(rt *runtimeStep) bool {
	switch rt.fwd {
	case stateSucceeded, stateStarted, stateUncertain:
	default:
		return false
	}
	return rt.comp != stateSucceeded
}

func (e *Engine) runCompensationOne(ctx context.Context, rt *runtimeStep) error {
	action := e.cfg.Handlers[rt.def.ID].Compensate

	for {
		rt.compTry++
		attempt := rt.compTry
		key := IdempotencyKey(e.sagaID, rt.def.ID, PhaseCompensate)

		if err := e.append(Record{
			Type:    RecStepStarted,
			SagaID:  e.sagaID,
			StepID:  rt.def.ID,
			Phase:   PhaseCompensate,
			Attempt: attempt,
			IdemKey: key,
		}); err != nil {
			return err
		}
		rt.comp = stateStarted
		e.hooks.beforeCompensate(e.sagaID, rt.def.ID, PhaseCompensate, attempt, key)

		actionCtx := &ActionContext{
			Context: ctx,
			SagaID:  e.sagaID,
			StepID:  rt.def.ID,
			Phase:   PhaseCompensate,
			Attempt: attempt,
			IdemKey: key,
		}
		actionErr := action(actionCtx)
		e.hooks.afterCompensate(e.sagaID, rt.def.ID, attempt, key, actionErr)

		if actionErr == nil {
			if err := e.append(Record{
				Type:    RecStepSucceeded,
				SagaID:  e.sagaID,
				StepID:  rt.def.ID,
				Phase:   PhaseCompensate,
				Attempt: attempt,
				IdemKey: key,
			}); err != nil {
				return err
			}
			rt.comp = stateSucceeded
			rt.compErr = ""
			return nil
		}

		uncertain := isAmbiguousError(actionErr)
		if err := e.append(Record{
			Type:      RecStepFailed,
			SagaID:    e.sagaID,
			StepID:    rt.def.ID,
			Phase:     PhaseCompensate,
			Attempt:   attempt,
			IdemKey:   key,
			Error:     actionErr.Error(),
			Uncertain: uncertain,
		}); err != nil {
			return err
		}
		if uncertain {
			rt.comp = stateUncertain
		} else {
			rt.comp = stateFailed
		}
		rt.compErr = actionErr.Error()

		if err := ctx.Err(); err != nil {
			return err
		}
		if e.backoff > 0 {
			timer := time.NewTimer(e.backoff)
			select {
			case <-timer.C:
			case <-ctx.Done():
				timer.Stop()
				return ctx.Err()
			}
		}
	}
}

// Compile-time guard that MemoryLog satisfies ExecutionLog.
var _ ExecutionLog = (*MemoryLog)(nil)
