package saga

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// Options configures the engine. All fields are optional.
type Options struct {
	// Now supplies timestamps for journal records.
	Now func() time.Time
	// Sleep waits between retry attempts. It should return promptly with
	// ctx.Err() when the context is cancelled.
	Sleep func(context.Context, time.Duration) error
	// Classify is used for errors that do not carry an explicit Transient or
	// Permanent classification. Unclassified errors are permanent by default.
	Classify func(error) FailureClass
	// OnRecord is called after a record has been durably appended and applied.
	// Returning an error stops the run without starting compensation; this is
	// intended for crash-injection tests.
	OnRecord func(Record) error
}

// Engine runs and recovers persistent sagas. Run calls sharing a run ID are
// serialized; distinct runs may proceed concurrently. Parallel step fan-out
// also executes concurrently inside a run.
type Engine struct {
	journal Journal
	opts    Options

	mu   sync.Mutex
	runs map[string]*runGate
}

type runGate struct {
	mu   sync.Mutex
	refs int
}

// NewEngine creates an engine backed by journal.
func NewEngine(journal Journal, opts Options) (*Engine, error) {
	if journal == nil {
		return nil, errors.New("saga: nil journal")
	}
	if opts.Now == nil {
		opts.Now = time.Now
	}
	if opts.Sleep == nil {
		opts.Sleep = sleepContext
	}
	return &Engine{journal: journal, opts: opts}, nil
}

func sleepContext(ctx context.Context, d time.Duration) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	if d <= 0 {
		return nil
	}
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-timer.C:
		return nil
	}
}

func (e *Engine) classify(err error) FailureClass {
	var classified *classifiedError
	if errors.As(err, &classified) {
		return classified.class
	}
	if e.opts.Classify != nil {
		if class := e.opts.Classify(err); class == TransientFailure || class == PermanentFailure {
			return class
		}
	}
	return PermanentFailure
}

// Run starts a new saga or resumes an existing one under runID. A successful
// forward execution returns StatusCommitted. A successful backward recovery
// returns StatusCompensated with a nil error: the orchestration did restore
// consistency, even though the business transaction was aborted.
func (e *Engine) Run(ctx context.Context, runID string, def *Definition) (*Result, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if runID == "" {
		return nil, fmt.Errorf("%w: empty run ID", ErrInvalidDefinition)
	}

	plan, err := compileDefinition(def)
	if err != nil {
		return nil, err
	}
	unlock := e.lockRun(runID)
	defer unlock()

	state, err := e.loadState(ctx, runID, plan)
	if err != nil {
		return nil, err
	}
	session := &runSession{engine: e, plan: plan, state: state}

	if !state.started {
		if err := session.append(ctx, Record{Type: EventSagaStarted, Detail: def.Name}); err != nil {
			return session.result(), err
		}
	}

	if state.committed || state.compensationDone {
		return session.result(), nil
	}
	if state.compensating {
		err := session.compensateAll(ctx)
		result := session.result()
		if err != nil {
			if errors.Is(err, ErrCompensationStalled) {
				result.Status = StatusCompensationStalled
			}
			return result, err
		}
		return result, nil
	}

	if state.pivotReached && !state.pivotRecorded {
		if err := session.append(ctx, Record{
			Type:   EventPivotReached,
			StepID: state.pivotPath,
			Detail: "recovered irreversible boundary",
		}); err != nil {
			return session.result(), err
		}
	}

	if !state.pivotReached {
		if path, terminal := hasTerminalFailure(state, plan, false); terminal {
			if err := session.reconcileInDoubt(ctx); err != nil {
				return session.result(), err
			}
			if session.pivotReachedNow() {
				detail := "pivot committed while reconciling in-doubt steps"
				if err := session.markForwardOnlyStalled(ctx, detail); err != nil {
					return session.result(), err
				}
				result := session.result()
				result.Status = StatusForwardOnlyStalled
				return result, fmt.Errorf("%w: %s", ErrForwardOnlyStalled, detail)
			}
			if err := session.beginCompensation(ctx, "terminal forward failure at "+path); err != nil {
				return session.result(), err
			}
			err := session.compensateAll(ctx)
			result := session.result()
			if err != nil {
				if errors.Is(err, ErrCompensationStalled) {
					result.Status = StatusCompensationStalled
				}
				return result, err
			}
			return result, nil
		}
	} else {
		if path, terminal := hasTerminalFailure(state, plan, true); terminal {
			if err := session.markForwardOnlyStalled(ctx, "retry budget exhausted at "+path); err != nil {
				return session.result(), err
			}
			result := session.result()
			result.Status = StatusForwardOnlyStalled
			return result, fmt.Errorf("%w: %s", ErrForwardOnlyStalled, path)
		}
	}

	var stop atomic.Bool
	err = session.executeDefinition(ctx, def, "", &stop)
	if err == nil {
		if err := session.append(ctx, Record{Type: EventSagaCommitted}); err != nil {
			return session.result(), err
		}
		return session.result(), nil
	}
	if ctxErr := ctx.Err(); ctxErr != nil {
		return session.result(), ctxErr
	}

	var forwardErr *forwardFailure
	if !errors.As(err, &forwardErr) {
		// Journal, hook, or other infrastructure failures must not be mistaken
		// for a business failure. The durable state remains resumable.
		return session.result(), err
	}

	if state.pivotReached {
		if markErr := session.markForwardOnlyStalled(ctx, err.Error()); markErr != nil {
			return session.result(), markErr
		}
		result := session.result()
		result.Status = StatusForwardOnlyStalled
		return result, fmt.Errorf("%w: %s", ErrForwardOnlyStalled, forwardErr.path)
	}

	if err := session.reconcileInDoubt(ctx); err != nil {
		return session.result(), err
	}
	if session.pivotReachedNow() && !state.pivotReached {
		detail := "pivot committed while reconciling in-doubt steps"
		if markErr := session.markForwardOnlyStalled(ctx, detail); markErr != nil {
			return session.result(), markErr
		}
		result := session.result()
		result.Status = StatusForwardOnlyStalled
		return result, fmt.Errorf("%w: %s", ErrForwardOnlyStalled, detail)
	}
	if beginErr := session.beginCompensation(ctx, err.Error()); beginErr != nil {
		return session.result(), beginErr
	}
	compErr := session.compensateAll(ctx)
	result := session.result()
	if compErr != nil {
		if errors.Is(compErr, ErrCompensationStalled) {
			result.Status = StatusCompensationStalled
		}
		return result, compErr
	}
	return result, nil
}

func (e *Engine) lockRun(runID string) func() {
	e.mu.Lock()
	if e.runs == nil {
		e.runs = make(map[string]*runGate)
	}
	gate := e.runs[runID]
	if gate == nil {
		gate = &runGate{}
		e.runs[runID] = gate
	}
	gate.refs++
	e.mu.Unlock()

	gate.mu.Lock()
	return func() {
		gate.mu.Unlock()
		e.mu.Lock()
		gate.refs--
		if gate.refs == 0 {
			delete(e.runs, runID)
		}
		e.mu.Unlock()
	}
}

type runSession struct {
	engine *Engine
	plan   *runPlan
	state  *runState

	mu    sync.Mutex
	fatal error
}

type stepState struct {
	path string

	started  bool
	attempts int
	// forwardPending is true only while the latest step_started record has no
	// matching success/failure record. Recovery must reconcile such attempts
	// even when an older attempt left a failure classification behind.
	forwardPending bool
	failure        FailureClass
	failureText    string
	success        bool
	successSeq     int64

	compensationStarted  bool
	compensationAttempts int
	compensationFailure  FailureClass
	compensationError    string
	compensationPending  bool
	compensated          bool
}

type runState struct {
	sagaID             string
	nextSeq            int64
	started            bool
	pivotReached       bool
	pivotRecorded      bool
	pivotPath          string
	compensating       bool
	committed          bool
	compensationDone   bool
	forwardOnlyStalled bool
	steps              map[string]*stepState
	history            []Record
}

func (st *runState) ensureStep(path string) *stepState {
	step := st.steps[path]
	if step == nil {
		step = &stepState{path: path}
		st.steps[path] = step
	}
	return step
}

func (st *runState) apply(record Record, plan *runPlan) error {
	switch record.Type {
	case EventSagaStarted:
		st.started = true
	case EventStepStarted:
		step := st.ensureStep(record.StepID)
		step.started = true
		step.attempts = record.Attempt
		step.forwardPending = true
	case EventStepSucceeded:
		step := st.ensureStep(record.StepID)
		step.started = true
		step.attempts = record.Attempt
		step.forwardPending = false
		step.success = true
		step.successSeq = record.Seq
		step.failure = ""
		step.failureText = ""
		if plan.isPivot(record.StepID) {
			st.pivotReached = true
			st.pivotPath = record.StepID
		}
	case EventStepFailed:
		step := st.ensureStep(record.StepID)
		step.started = true
		step.attempts = record.Attempt
		step.forwardPending = false
		step.failure = record.FailureClass
		step.failureText = record.Error
	case EventSagaCompensating:
		st.compensating = true
	case EventCompensationStarted:
		step := st.ensureStep(record.StepID)
		step.compensationStarted = true
		step.compensationAttempts = record.Attempt
		step.compensationPending = true
	case EventCompensationSucceeded:
		step := st.ensureStep(record.StepID)
		step.compensated = true
		step.compensationFailure = ""
		step.compensationError = ""
		step.compensationPending = false
	case EventCompensationSkipped:
		step := st.ensureStep(record.StepID)
		step.compensated = true
		step.compensationFailure = ""
		step.compensationError = ""
		step.compensationPending = false
	case EventCompensationFailed:
		step := st.ensureStep(record.StepID)
		step.compensationAttempts = record.Attempt
		step.compensationFailure = record.FailureClass
		step.compensationError = record.Error
		step.compensationPending = false
	case EventPivotReached:
		st.pivotReached = true
		st.pivotRecorded = true
		st.pivotPath = record.StepID
	case EventSagaCommitted:
		st.committed = true
	case EventSagaCompensated:
		st.compensationDone = true
	case EventSagaForwardOnlyStalled:
		st.forwardOnlyStalled = true
	default:
		return fmt.Errorf("%w: unknown event %q", ErrDefinitionMismatch, record.Type)
	}
	return nil
}

func (s *runSession) append(ctx context.Context, record Record) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.fatal != nil {
		return s.fatal
	}
	record.Version = recordVersion
	record.Seq = s.state.nextSeq
	record.At = s.engine.opts.Now().UTC()
	record.SagaID = s.state.sagaID
	record.Definition = s.plan.def.Name
	if err := s.engine.journal.Append(ctx, record); err != nil {
		s.fatal = err
		return err
	}
	if err := s.state.apply(record, s.plan); err != nil {
		s.fatal = err
		return err
	}
	s.state.history = append(s.state.history, record)
	s.state.nextSeq++
	if s.engine.opts.OnRecord != nil {
		if err := s.engine.opts.OnRecord(record); err != nil {
			wrapped := fmt.Errorf("saga: on-record hook: %w", err)
			s.fatal = wrapped
			return wrapped
		}
	}
	return nil
}

func (s *runSession) stepSnapshot(path string) stepState {
	s.mu.Lock()
	defer s.mu.Unlock()
	if step := s.state.steps[path]; step != nil {
		return *step
	}
	return stepState{path: path}
}

func (s *runSession) pivotReachedNow() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.state.pivotReached
}

func (s *runSession) result() *Result {
	result := &Result{
		SagaID:       s.state.sagaID,
		Definition:   s.plan.def.Name,
		Status:       StatusRunning,
		PivotReached: s.state.pivotReached,
	}
	switch {
	case s.state.committed:
		result.Status = StatusCommitted
	case s.state.compensationDone:
		result.Status = StatusCompensated
	case s.state.compensating:
		result.Status = StatusCompensating
	}
	if s.state.forwardOnlyStalled && !s.state.committed && !s.state.compensationDone {
		result.Status = StatusForwardOnlyStalled
	}
	for _, path := range s.plan.leafOrder {
		step := s.state.steps[path]
		item := StepResult{StepID: path}
		if step != nil {
			item.ForwardAttempts = step.attempts
			item.CompensationAttempts = step.compensationAttempts
			item.SuccessSeq = step.successSeq
			item.Succeeded = step.success
			item.Compensated = step.compensated
		}
		result.Steps = append(result.Steps, item)
	}
	result.History = append([]Record(nil), s.state.history...)
	return result
}

type runPlan struct {
	def        *Definition
	leaves     map[string]*leafSpec
	leafOrder  []string
	pivotPaths map[string]struct{}
}

type leafSpec struct {
	path               string
	step               *Step
	forwardPolicy      RetryPolicy
	compensationPolicy RetryPolicy
	pivot              bool
}

func (p *runPlan) isPivot(path string) bool {
	_, ok := p.pivotPaths[path]
	return ok
}

func compileDefinition(def *Definition) (*runPlan, error) {
	if def == nil {
		return nil, fmt.Errorf("%w: nil definition", ErrInvalidDefinition)
	}
	plan := &runPlan{
		def:        def,
		leaves:     make(map[string]*leafSpec),
		pivotPaths: make(map[string]struct{}),
	}
	seen := make(map[*Definition]bool)
	if _, err := plan.walk(def, "", "", seen); err != nil {
		return nil, err
	}
	for path, leaf := range plan.leaves {
		leaf.pivot = plan.isPivot(path)
	}
	return plan, nil
}

// walk returns the leaves under def keyed by a path relative to def's root.
func (p *runPlan) walk(def *Definition, absPrefix, relPrefix string, seen map[*Definition]bool) (map[string]string, error) {
	if seen[def] {
		return nil, fmt.Errorf("%w: recursive nested saga %q", ErrInvalidDefinition, def.Name)
	}
	seen[def] = true
	defer delete(seen, def)

	if def.Name == "" {
		return nil, fmt.Errorf("%w: definition name is empty", ErrInvalidDefinition)
	}
	if len(def.Stages) == 0 {
		return nil, fmt.Errorf("%w: definition %q has no stages", ErrInvalidDefinition, def.Name)
	}

	local := make(map[string]string)
	stageIDs := make(map[string]struct{})
	for i := range def.Stages {
		stage := &def.Stages[i]
		if stage.ID == "" || strings.Contains(stage.ID, "/") {
			return nil, fmt.Errorf("%w: invalid stage ID %q", ErrInvalidDefinition, stage.ID)
		}
		if _, exists := stageIDs[stage.ID]; exists {
			return nil, fmt.Errorf("%w: duplicate stage ID %q in %q", ErrInvalidDefinition, stage.ID, def.Name)
		}
		stageIDs[stage.ID] = struct{}{}
		if len(stage.Steps) == 0 {
			return nil, fmt.Errorf("%w: stage %q has no steps", ErrInvalidDefinition, stage.ID)
		}

		stepIDs := make(map[string]struct{})
		for j := range stage.Steps {
			step := &stage.Steps[j]
			if step.ID == "" || strings.Contains(step.ID, "/") {
				return nil, fmt.Errorf("%w: invalid step ID %q", ErrInvalidDefinition, step.ID)
			}
			if _, exists := stepIDs[step.ID]; exists {
				return nil, fmt.Errorf("%w: duplicate step ID %q in stage %q", ErrInvalidDefinition, step.ID, stage.ID)
			}
			stepIDs[step.ID] = struct{}{}

			relPath := joinPath(relPrefix, stage.ID, step.ID)
			absPath := joinPath(absPrefix, stage.ID, step.ID)
			if step.Saga != nil {
				if step.Forward != nil || step.Compensate != nil {
					return nil, fmt.Errorf("%w: nested saga step %q cannot have actions", ErrInvalidDefinition, absPath)
				}
				childLocal, err := p.walk(step.Saga, absPath, "", seen)
				if err != nil {
					return nil, err
				}
				for childRel, childAbs := range childLocal {
					local[joinPath(relPath, childRel)] = childAbs
				}
				continue
			}
			if step.Forward == nil {
				return nil, fmt.Errorf("%w: leaf step %q has no forward action", ErrInvalidDefinition, absPath)
			}
			if _, exists := p.leaves[absPath]; exists {
				return nil, fmt.Errorf("%w: duplicate leaf path %q", ErrInvalidDefinition, absPath)
			}
			policy := def.ForwardPolicy
			if step.ForwardPolicy != nil {
				policy = *step.ForwardPolicy
			}
			compPolicy := def.CompensationPolicy
			if step.CompensationPolicy != nil {
				compPolicy = *step.CompensationPolicy
			}
			leaf := &leafSpec{
				path:               absPath,
				step:               step,
				forwardPolicy:      policy,
				compensationPolicy: compPolicy,
			}
			p.leaves[absPath] = leaf
			p.leafOrder = append(p.leafOrder, absPath)
			local[relPath] = absPath
		}
	}

	if def.PivotStep != "" {
		pivotAbs, ok := local[def.PivotStep]
		if !ok {
			var matches []string
			for relPath, absPath := range local {
				if lastPathSegment(relPath) == def.PivotStep {
					matches = append(matches, absPath)
				}
			}
			if len(matches) == 1 {
				pivotAbs = matches[0]
				ok = true
			} else if len(matches) > 1 {
				return nil, fmt.Errorf("%w: ambiguous pivot step %q in definition %q", ErrInvalidDefinition, def.PivotStep, def.Name)
			}
		}
		if !ok {
			return nil, fmt.Errorf("%w: pivot step %q not found in definition %q", ErrInvalidDefinition, def.PivotStep, def.Name)
		}
		p.pivotPaths[pivotAbs] = struct{}{}
	}
	return local, nil
}

func joinPath(parts ...string) string {
	var nonempty []string
	for _, part := range parts {
		if part != "" {
			nonempty = append(nonempty, part)
		}
	}
	return strings.Join(nonempty, "/")
}

func lastPathSegment(path string) string {
	if i := strings.LastIndexByte(path, '/'); i >= 0 {
		return path[i+1:]
	}
	return path
}

func (e *Engine) loadState(ctx context.Context, sagaID string, plan *runPlan) (*runState, error) {
	records, err := e.journal.Load(ctx, sagaID)
	if err != nil {
		return nil, err
	}
	state := &runState{sagaID: sagaID, nextSeq: 1, steps: make(map[string]*stepState)}
	if len(records) == 0 {
		return state, nil
	}
	var lastSeq int64
	for i, record := range records {
		if record.Version != recordVersion {
			return nil, fmt.Errorf("%w: unsupported record version %d", ErrDefinitionMismatch, record.Version)
		}
		if record.SagaID != sagaID {
			return nil, fmt.Errorf("%w: journal record belongs to run %q", ErrDefinitionMismatch, record.SagaID)
		}
		if record.Definition != plan.def.Name {
			return nil, fmt.Errorf("%w: journal definition %q, supplied %q", ErrDefinitionMismatch, record.Definition, plan.def.Name)
		}
		if record.Seq <= lastSeq {
			return nil, fmt.Errorf("%w: non-monotonic sequence %d after %d", ErrDefinitionMismatch, record.Seq, lastSeq)
		}
		if i == 0 && record.Type != EventSagaStarted {
			return nil, fmt.Errorf("%w: journal does not start with saga_started", ErrDefinitionMismatch)
		}
		switch record.Type {
		case EventStepStarted, EventStepSucceeded, EventStepFailed,
			EventCompensationStarted, EventCompensationSucceeded,
			EventCompensationSkipped, EventCompensationFailed:
			if _, ok := plan.leaves[record.StepID]; !ok {
				return nil, fmt.Errorf("%w: journal references unknown step %q", ErrDefinitionMismatch, record.StepID)
			}
		}
		if err := state.apply(record, plan); err != nil {
			return nil, err
		}
		lastSeq = record.Seq
		if record.Seq+1 > state.nextSeq {
			state.nextSeq = record.Seq + 1
		}
		state.history = append(state.history, record)
	}
	return state, nil
}

func hasTerminalFailure(state *runState, plan *runPlan, pivotReached bool) (string, bool) {
	for path, step := range state.steps {
		if step.success || step.failure == "" {
			continue
		}
		if step.forwardPending {
			continue
		}
		leaf := plan.leaves[path]
		if leaf == nil {
			continue
		}
		maxAttempts := leaf.forwardPolicy.maxAttempts()
		if !pivotReached && step.failure == PermanentFailure {
			return path, true
		}
		if maxAttempts > 0 && step.attempts >= maxAttempts {
			return path, true
		}
	}
	return "", false
}

var errStopped = errors.New("saga: stopped after sibling failure")

type forwardFailure struct {
	path  string
	class FailureClass
	err   error
}

func (f *forwardFailure) Error() string {
	if f.err != nil {
		return fmt.Sprintf("saga: forward step %s failed (%s): %v", f.path, f.class, f.err)
	}
	return fmt.Sprintf("saga: forward step %s failed (%s)", f.path, f.class)
}

func (f *forwardFailure) Unwrap() error {
	return f.err
}

func (s *runSession) executeDefinition(ctx context.Context, def *Definition, prefix string, stop *atomic.Bool) error {
	for i := range def.Stages {
		stage := &def.Stages[i]
		if stage.Parallel {
			errs := make([]error, len(stage.Steps))
			var wg sync.WaitGroup
			for j := range stage.Steps {
				j := j
				wg.Add(1)
				go func() {
					defer wg.Done()
					errs[j] = s.executeStep(ctx, stage, &stage.Steps[j], prefix, stop)
				}()
			}
			wg.Wait()

			var first error
			for _, err := range errs {
				if err == nil || errors.Is(err, errStopped) {
					continue
				}
				first = err
				break
			}
			if first != nil {
				return first
			}
			continue
		}

		for j := range stage.Steps {
			if stop.Load() {
				return errStopped
			}
			if err := s.executeStep(ctx, stage, &stage.Steps[j], prefix, stop); err != nil {
				return err
			}
		}
	}
	return nil
}

func (s *runSession) executeStep(ctx context.Context, stage *Stage, step *Step, prefix string, stop *atomic.Bool) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	if stop.Load() {
		return errStopped
	}
	path := joinPath(prefix, stage.ID, step.ID)
	if step.Saga != nil {
		err := s.executeDefinition(ctx, step.Saga, path, stop)
		var forwardErr *forwardFailure
		if errors.As(err, &forwardErr) {
			stop.Store(true)
		}
		return err
	}

	leaf := s.plan.leaves[path]
	if leaf == nil {
		return fmt.Errorf("%w: missing leaf %q", ErrInvalidDefinition, path)
	}
	err := s.executeLeaf(ctx, leaf, stop)
	var forwardErr *forwardFailure
	if errors.As(err, &forwardErr) {
		stop.Store(true)
	}
	return err
}

func (s *runSession) executeLeaf(ctx context.Context, leaf *leafSpec, stop *atomic.Bool) error {
	step := s.stepSnapshot(leaf.path)
	if step.success {
		return nil
	}
	maxAttempts := leaf.forwardPolicy.maxAttempts()

	if step.failure != "" && !step.forwardPending {
		if !s.pivotReachedNow() && step.failure == PermanentFailure {
			return &forwardFailure{path: leaf.path, class: step.failure, err: errors.New(step.failureText)}
		}
		if maxAttempts > 0 && step.attempts >= maxAttempts {
			return &forwardFailure{path: leaf.path, class: step.failure, err: errors.New(step.failureText)}
		}
	}

	for {
		if err := ctx.Err(); err != nil {
			return err
		}
		if stop.Load() {
			return errStopped
		}
		step = s.stepSnapshot(leaf.path)
		attempt := step.attempts + 1
		if step.forwardPending {
			attempt = step.attempts
		}
		if err := s.append(ctx, Record{
			Type:    EventStepStarted,
			StepID:  leaf.path,
			Attempt: attempt,
		}); err != nil {
			return err
		}

		actionErr := leaf.step.Forward(ctx, &Scope{
			SagaID:         s.state.sagaID,
			StepID:         leaf.path,
			Attempt:        attempt,
			IdempotencyKey: s.state.sagaID + "|" + leaf.path + "|forward",
		})
		if actionErr == nil {
			if err := s.append(ctx, Record{
				Type:    EventStepSucceeded,
				StepID:  leaf.path,
				Attempt: attempt,
			}); err != nil {
				return err
			}
			if leaf.pivot {
				if err := s.append(ctx, Record{
					Type:    EventPivotReached,
					StepID:  leaf.path,
					Attempt: attempt,
					Detail:  "irreversible boundary committed",
				}); err != nil {
					return err
				}
			}
			return nil
		}

		class := s.engine.classify(actionErr)
		detail := ""
		if ctx.Err() != nil {
			// A shutdown can interrupt any action. Record the attempt as
			// transient so recovery retries instead of treating cancellation
			// as a business rejection.
			class = TransientFailure
		}
		if s.pivotReachedNow() && class == PermanentFailure {
			detail = "pivot reached: permanent failure treated as forward-only retry"
		}
		if ctx.Err() != nil {
			detail = "context cancelled during action"
		}
		if err := s.append(ctx, Record{
			Type:         EventStepFailed,
			StepID:       leaf.path,
			Attempt:      attempt,
			FailureClass: class,
			Error:        actionErr.Error(),
			Detail:       detail,
		}); err != nil {
			return err
		}
		if ctx.Err() != nil {
			return ctx.Err()
		}
		if class == PermanentFailure && !s.pivotReachedNow() {
			stop.Store(true)
			return &forwardFailure{path: leaf.path, class: class, err: actionErr}
		}
		if maxAttempts > 0 && attempt >= maxAttempts {
			stop.Store(true)
			return &forwardFailure{path: leaf.path, class: class, err: actionErr}
		}
		if stop.Load() {
			return errStopped
		}
		if err := s.engine.opts.Sleep(ctx, leaf.forwardPolicy.delay(attempt)); err != nil {
			return err
		}
	}
}

func (s *runSession) beginCompensation(ctx context.Context, detail string) error {
	if s.state.compensating {
		return nil
	}
	return s.append(ctx, Record{
		Type:   EventSagaCompensating,
		Detail: detail,
	})
}

// reconcileInDoubt settles forward attempts that were durably started but
// never reached a terminal record before the previous process exited. Replaying
// them with the same idempotency key is the only safe way to discover whether
// their side effect exists; successful reconciliations then participate in the
// normal reverse compensation order.
func (s *runSession) reconcileInDoubt(ctx context.Context) error {
	for _, path := range s.plan.leafOrder {
		step := s.stepSnapshot(path)
		if !step.forwardPending || step.success {
			continue
		}
		leaf := s.plan.leaves[path]
		if leaf == nil {
			return fmt.Errorf("%w: unknown in-doubt step %q", ErrDefinitionMismatch, path)
		}
		var stop atomic.Bool
		err := s.executeLeaf(ctx, leaf, &stop)
		if err == nil || errors.Is(err, errStopped) {
			continue
		}
		var forwardErr *forwardFailure
		if errors.As(err, &forwardErr) {
			continue
		}
		return err
	}
	return nil
}

func (s *runSession) markForwardOnlyStalled(ctx context.Context, detail string) error {
	if s.state.forwardOnlyStalled {
		return nil
	}
	if err := s.append(ctx, Record{
		Type:   EventSagaForwardOnlyStalled,
		Detail: detail,
	}); err != nil {
		return err
	}
	return nil
}

type compensationOrder struct {
	path string
	seq  int64
}

func (s *runSession) compensateAll(ctx context.Context) error {
	var order []compensationOrder
	for path, step := range s.state.steps {
		if step.success {
			order = append(order, compensationOrder{path: path, seq: step.successSeq})
		}
	}
	sort.Slice(order, func(i, j int) bool {
		if order[i].seq == order[j].seq {
			return order[i].path > order[j].path
		}
		return order[i].seq > order[j].seq
	})

	for _, item := range order {
		step := s.state.steps[item.path]
		if step == nil || step.compensated {
			continue
		}
		leaf := s.plan.leaves[item.path]
		if leaf == nil {
			return fmt.Errorf("%w: success journal references unknown step %q", ErrDefinitionMismatch, item.path)
		}

		if leaf.step.Compensate == nil {
			if err := s.append(ctx, Record{
				Type:   EventCompensationSkipped,
				StepID: item.path,
				Detail: "no compensation action",
			}); err != nil {
				return err
			}
			continue
		}

		maxAttempts := leaf.compensationPolicy.maxAttempts()
		if step.compensationFailure == PermanentFailure && !step.compensationPending {
			return fmt.Errorf("%w: step %s has a permanent compensation failure: %s",
				ErrCompensationStalled, item.path, step.compensationError)
		}
		if maxAttempts > 0 && !step.compensationPending && step.compensationFailure != "" && step.compensationAttempts >= maxAttempts {
			return fmt.Errorf("%w: step %s exhausted %d compensation attempts: %s",
				ErrCompensationStalled, item.path, maxAttempts, step.compensationError)
		}

		for {
			if err := ctx.Err(); err != nil {
				return err
			}
			attempt := step.compensationAttempts + 1
			if step.compensationPending {
				attempt = step.compensationAttempts
			}
			if err := s.append(ctx, Record{
				Type:    EventCompensationStarted,
				StepID:  item.path,
				Attempt: attempt,
			}); err != nil {
				return err
			}
			actionErr := leaf.step.Compensate(ctx, &Scope{
				SagaID:         s.state.sagaID,
				StepID:         item.path,
				Attempt:        attempt,
				Compensation:   true,
				IdempotencyKey: s.state.sagaID + "|" + item.path + "|compensate",
			})
			if actionErr == nil {
				if err := s.append(ctx, Record{
					Type:    EventCompensationSucceeded,
					StepID:  item.path,
					Attempt: attempt,
				}); err != nil {
					return err
				}
				break
			}

			class := s.engine.classify(actionErr)
			if ctx.Err() != nil {
				class = TransientFailure
			}
			if err := s.append(ctx, Record{
				Type:         EventCompensationFailed,
				StepID:       item.path,
				Attempt:      attempt,
				FailureClass: class,
				Error:        actionErr.Error(),
			}); err != nil {
				return err
			}
			if ctx.Err() != nil {
				return ctx.Err()
			}
			if class == PermanentFailure {
				return fmt.Errorf("%w: step %s compensation rejected: %v",
					ErrCompensationStalled, item.path, actionErr)
			}
			if maxAttempts > 0 && attempt >= maxAttempts {
				return fmt.Errorf("%w: step %s exhausted %d compensation attempts: %v",
					ErrCompensationStalled, item.path, maxAttempts, actionErr)
			}
			if err := s.engine.opts.Sleep(ctx, leaf.compensationPolicy.delay(attempt)); err != nil {
				return err
			}
		}
	}

	if err := s.append(ctx, Record{Type: EventSagaCompensated}); err != nil {
		return err
	}
	return nil
}
