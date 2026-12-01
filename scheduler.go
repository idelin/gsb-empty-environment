package scheduler

import (
	"fmt"
	"math"
	"sort"
	"sync"
	"time"
)

// Scheduler is the master-side stage/task scheduler. All exported methods are
// safe for concurrent use, although a single job is typically driven by one
// event loop.
type Scheduler struct {
	mu sync.Mutex

	job      JobSpec
	opts     Options
	tracker  *MapOutputTracker
	stages   map[StageID]*stageState
	order    []StageID
	ancestor map[StageID]map[StageID]bool

	attempts    map[AttemptID]*TaskAttempt
	nextAttempt AttemptID
	state       JobState
	stats       Stats
}

type stageState struct {
	spec     StageSpec
	parents  []StageID
	epoch    AttemptEpoch
	failures int
	done     bool
	tasks    []*taskState
}

type taskState struct {
	id TaskID

	committed        bool
	committedAttempt AttemptID
	attempts         []AttemptID
	active           []AttemptID
	failureCount     int
	specCount        int
	lastSpeculation  time.Time
}

// New validates job and returns a scheduler in JobPending state. The DAG must
// be acyclic and every parent must exist.
func New(job JobSpec, opts Options) (*Scheduler, error) {
	opts.normalize()

	if len(job.Stages) == 0 {
		return nil, fmt.Errorf("%w: job has no stages", ErrInvalidJob)
	}

	specs := make(map[StageID]StageSpec, len(job.Stages))
	for _, st := range job.Stages {
		if _, exists := specs[st.ID]; exists {
			return nil, fmt.Errorf("%w: duplicate stage id %d", ErrInvalidJob, st.ID)
		}
		if st.Partitions <= 0 {
			return nil, fmt.Errorf("%w: stage %d has no partitions", ErrInvalidJob, st.ID)
		}
		specs[st.ID] = st
	}

	children := make(map[StageID][]StageID, len(specs))
	indegree := make(map[StageID]int, len(specs))
	normalizedParents := make(map[StageID][]StageID, len(specs))
	for _, st := range job.Stages {
		seen := make(map[StageID]bool, len(st.Parents))
		parents := make([]StageID, 0, len(st.Parents))
		for _, parent := range st.Parents {
			if parent == st.ID {
				return nil, fmt.Errorf("%w: stage %d depends on itself", ErrInvalidJob, st.ID)
			}
			if _, exists := specs[parent]; !exists {
				return nil, fmt.Errorf("%w: stage %d has unknown parent %d", ErrInvalidJob, st.ID, parent)
			}
			if seen[parent] {
				continue
			}
			seen[parent] = true
			parents = append(parents, parent)
		}
		normalizedParents[st.ID] = parents
		indegree[st.ID] = len(parents)
		for _, parent := range parents {
			children[parent] = append(children[parent], st.ID)
		}
	}

	// Deterministic Kahn topological sort preserving declaration order among
	// newly-ready stages.
	order := make([]StageID, 0, len(specs))
	queue := make([]StageID, 0, len(specs))
	for _, st := range job.Stages {
		if indegree[st.ID] == 0 {
			queue = append(queue, st.ID)
		}
	}
	for head := 0; head < len(queue); head++ {
		id := queue[head]
		order = append(order, id)
		for _, child := range children[id] {
			indegree[child]--
			if indegree[child] == 0 {
				queue = append(queue, child)
			}
		}
	}
	if len(order) != len(specs) {
		return nil, fmt.Errorf("%w: stage graph contains a cycle", ErrInvalidJob)
	}

	ancestor := make(map[StageID]map[StageID]bool, len(specs))
	for _, id := range order {
		set := make(map[StageID]bool)
		for _, parent := range normalizedParents[id] {
			set[parent] = true
			for a := range ancestor[parent] {
				set[a] = true
			}
		}
		ancestor[id] = set
	}

	s := &Scheduler{
		job:         job,
		opts:        opts,
		tracker:     NewMapOutputTracker(),
		stages:      make(map[StageID]*stageState, len(specs)),
		order:       order,
		ancestor:    ancestor,
		attempts:    make(map[AttemptID]*TaskAttempt),
		nextAttempt: 1,
		state:       JobPending,
	}

	for _, id := range order {
		st := specs[id]
		ss := &stageState{
			spec:    st,
			parents: append([]StageID(nil), normalizedParents[id]...),
			epoch:   1,
			tasks:   make([]*taskState, st.Partitions),
		}
		for p := 0; p < st.Partitions; p++ {
			ss.tasks[p] = &taskState{id: TaskID{Stage: id, Partition: PartitionID(p)}}
		}
		s.stages[id] = ss
	}
	return s, nil
}

// NewScheduler is an alias for New.
func NewScheduler(job JobSpec, opts Options) (*Scheduler, error) {
	return New(job, opts)
}

// Tracker exposes the read side of the shuffle output table.
func (s *Scheduler) Tracker() *MapOutputTracker {
	return s.tracker
}

// State returns the current job state.
func (s *Scheduler) State() JobState {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.state
}

// Stats returns a snapshot of scheduler counters.
func (s *Scheduler) Stats() Stats {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.stats
}

// Start moves a pending job to running and returns its initial launches.
func (s *Scheduler) Start(now time.Time) []Action {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobPending {
		return nil
	}
	s.state = JobRunning
	return s.scheduleReadyLocked(now)
}

// Tick drives scheduling work that is not triggered by a specific report:
// pending ready tasks and speculative copies of long-tail attempts.
func (s *Scheduler) Tick(now time.Time) []Action {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil
	}
	actions := s.scheduleReadyLocked(now)
	actions = append(actions, s.maybeSpeculateLocked(now)...)
	return actions
}

// ReportStarted records that an executor accepted a launched attempt.
func (s *Scheduler) ReportStarted(id AttemptID, executor string, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	a, st, err := s.lookupAttemptLocked(id)
	if err != nil {
		return nil, err
	}
	if a.Epoch != st.epoch {
		s.stats.LateReports++
		return s.invalidateStaleAttemptLocked(a, "stale start report", now), fmt.Errorf("%w: attempt %d epoch %d, stage epoch %d",
			ErrStaleAttempt, a.ID, a.Epoch, st.epoch)
	}
	if a.State.Terminal() {
		return nil, ErrAttemptTerminal
	}
	a.State = AttemptRunning
	if executor != "" {
		a.Executor = executor
	}
	if a.StartedAt.IsZero() {
		a.StartedAt = now
	}
	return nil, nil
}

// ReportProgress records monotonic progress in [0, 1]. A pending attempt is
// implicitly moved to running, so callers that only emit progress reports need
// not send a separate start event.
func (s *Scheduler) ReportProgress(id AttemptID, progress float64, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	a, st, err := s.lookupAttemptLocked(id)
	if err != nil {
		return nil, err
	}
	if a.Epoch != st.epoch {
		s.stats.LateReports++
		return s.invalidateStaleAttemptLocked(a, "stale progress report", now), fmt.Errorf("%w: attempt %d epoch %d, stage epoch %d",
			ErrStaleAttempt, a.ID, a.Epoch, st.epoch)
	}
	if a.State.Terminal() {
		return nil, ErrAttemptTerminal
	}
	if math.IsNaN(progress) || math.IsInf(progress, 0) {
		return nil, ErrInvalidProgress
	}
	if progress < 0 {
		progress = 0
	}
	if progress > 1 {
		progress = 1
	}
	if progress > a.Progress {
		a.Progress = progress
	}
	if a.State == AttemptPending {
		a.State = AttemptRunning
	}
	if a.StartedAt.IsZero() {
		a.StartedAt = now
	}
	return nil, nil
}

// ReportSuccess completes an attempt and atomically commits its output if it is
// the first valid completion for the partition in the current stage epoch.
//
// A stale-epoch report returns ErrStaleAttempt. A same-epoch report that loses
// to another attempt returns ErrTaskAlreadyCommitted. In both cases no state
// in the output table changes.
func (s *Scheduler) ReportSuccess(id AttemptID, out OutputLocation, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	a, st, err := s.lookupAttemptLocked(id)
	if err != nil {
		return nil, err
	}
	t := st.tasks[a.Task.Partition]

	if a.Epoch != st.epoch {
		s.stats.LateReports++
		return s.invalidateStaleAttemptLocked(a, "stale success report", now), fmt.Errorf("%w: attempt %d epoch %d, stage epoch %d",
			ErrStaleAttempt, a.ID, a.Epoch, st.epoch)
	}

	// First successful commit wins. Every other completion, including one
	// racing speculative attempt, is rejected without touching the tracker.
	if t.committed {
		s.stats.DuplicateCommits++
		var actions []Action
		if !a.State.Terminal() {
			if kill := s.killAttemptLocked(a, "output already committed", now); kill != nil {
				actions = append(actions, *kill)
			}
		}
		return actions, fmt.Errorf("%w: %s", ErrTaskAlreadyCommitted, t.id)
	}
	if a.State.Terminal() {
		return nil, ErrAttemptTerminal
	}

	if out.Executor == "" {
		out.Executor = a.Executor
	}
	committed := s.tracker.Commit(MapOutput{
		Stage:     t.id.Stage,
		Partition: t.id.Partition,
		Attempt:   a.ID,
		Epoch:     a.Epoch,
		Executor:  out.Executor,
		Address:   out.Address,
		Size:      out.Size,
	})
	if !committed {
		// The scheduler's task bookkeeping and the tracker must not diverge.
		// Treat this as a lost race instead of overwriting the winner.
		s.stats.DuplicateCommits++
		return nil, fmt.Errorf("%w: tracker already has %s", ErrTaskAlreadyCommitted, t.id)
	}

	a.State = AttemptSucceeded
	a.Progress = 1
	a.FinishedAt = now
	if a.StartedAt.IsZero() {
		a.StartedAt = now
	}
	t.committed = true
	t.committedAttempt = a.ID
	s.stats.Commits++

	actions := s.killTaskDuplicatesLocked(t, a.ID, "superseded by committed attempt", now)
	actions = append(actions, s.advanceLocked(now)...)
	return actions, nil
}

// ReportFailure fails an attempt. Non-speculative attempts count toward the
// task's retry budget; exceeding Options.MaxTaskFailures retries the stage.
func (s *Scheduler) ReportFailure(id AttemptID, reason string, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	a, st, err := s.lookupAttemptLocked(id)
	if err != nil {
		return nil, err
	}
	t := st.tasks[a.Task.Partition]

	if a.Epoch != st.epoch {
		s.stats.LateReports++
		return s.invalidateStaleAttemptLocked(a, "stale failure report", now), fmt.Errorf("%w: attempt %d epoch %d, stage epoch %d",
			ErrStaleAttempt, a.ID, a.Epoch, st.epoch)
	}
	if t.committed {
		var actions []Action
		if !a.State.Terminal() {
			if kill := s.killAttemptLocked(a, "task already committed", now); kill != nil {
				actions = append(actions, *kill)
			}
		}
		return actions, fmt.Errorf("%w: %s", ErrTaskAlreadyCommitted, t.id)
	}
	if a.State.Terminal() {
		return nil, ErrAttemptTerminal
	}
	if reason == "" {
		reason = "attempt failed"
	}
	return s.onAttemptFailedLocked(a, reason, now), nil
}

// ReportFetchFailed handles a reducer's FetchFailed event. Only the reported
// (or executor-derived) map partitions are invalidated and recomputed; other
// committed map outputs survive. A new stage epoch fences late reports from the
// previous generation.
func (s *Scheduler) ReportFetchFailed(ev FetchFailed, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	st, ok := s.stages[ev.MapStage]
	if !ok {
		return nil, fmt.Errorf("%w: %d", ErrUnknownStage, ev.MapStage)
	}

	var reducer *TaskAttempt
	var reducerStage *stageState
	if ev.Reducer != 0 {
		var err error
		reducer, reducerStage, err = s.lookupAttemptLocked(ev.Reducer)
		if err != nil {
			return nil, err
		}
		if !s.ancestor[reducer.Task.Stage][ev.MapStage] {
			return nil, fmt.Errorf("%w: stage %d does not depend on %d",
				ErrNotDependency, reducer.Task.Stage, ev.MapStage)
		}
		if reducer.Epoch != reducerStage.epoch {
			s.stats.LateReports++
			return s.invalidateStaleAttemptLocked(reducer, "stale fetch failure report", now), fmt.Errorf(
				"%w: attempt %d epoch %d, stage epoch %d",
				ErrStaleAttempt, reducer.ID, reducer.Epoch, reducerStage.epoch)
		}
		if reducer.State.Terminal() {
			return nil, ErrAttemptTerminal
		}
		if reducerStage.tasks[reducer.Task.Partition].committed {
			return nil, fmt.Errorf("%w: %s", ErrTaskAlreadyCommitted, reducer.Task)
		}
	}

	reported, err := s.resolveFetchPartitionsLocked(st, ev)
	if err != nil {
		return nil, err
	}
	valid := make([]PartitionID, 0, len(reported))
	for _, p := range reported {
		if s.tracker.Valid(st.spec.ID, p) {
			valid = append(valid, p)
		}
	}

	var actions []Action
	cause := ev.Cause
	if cause == "" {
		cause = "fetch failed"
	}
	if reducer != nil {
		reducer.State = AttemptFailed
		reducer.FinishedAt = now
		reducer.Reason = cause
		actions = append(actions,
			s.killTaskDuplicatesLocked(reducerStage.tasks[reducer.Task.Partition], reducer.ID,
				"fetch failed, retrying task", now)...)
	}

	s.stats.FetchFailures++
	if len(valid) == 0 {
		// The output was already invalidated by an earlier report. Do not burn
		// another stage generation, but let a failed reducer retry.
		actions = append(actions, s.scheduleReadyLocked(now)...)
		return actions, nil
	}

	actions = append(actions, s.recomputeStageLocked(st, valid, cause, now)...)
	return actions, nil
}

// ReportExecutorLost invalidates every committed output on executor and
// recomputes the minimal set of producing map partitions per stage. Running
// attempts on the lost executor are failed and retried.
func (s *Scheduler) ReportExecutorLost(executor string, now time.Time) ([]Action, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.state != JobRunning {
		return nil, ErrJobFinished
	}
	if executor == "" {
		return nil, ErrMissingFetchInfo
	}

	var actions []Action
	for _, id := range s.order {
		st := s.stages[id]
		parts := s.tracker.OutputsOnExecutor(id, executor)
		if len(parts) == 0 {
			continue
		}
		actions = append(actions, s.recomputeStageLocked(st, parts, "executor lost: "+executor, now)...)
		if s.state != JobRunning {
			return actions, nil
		}
	}

	for _, id := range s.order {
		st := s.stages[id]
		for _, t := range st.tasks {
			for _, aid := range t.active {
				a := s.attempts[aid]
				if a.State.Terminal() || a.Executor != executor {
					continue
				}
				if t.committed {
					if kill := s.killAttemptLocked(a, "executor lost: "+executor, now); kill != nil {
						actions = append(actions, *kill)
					}
					continue
				}
				actions = append(actions, s.onAttemptFailedLocked(a, "executor lost: "+executor, now)...)
				if s.state != JobRunning {
					return actions, nil
				}
			}
		}
	}

	actions = append(actions, s.scheduleReadyLocked(now)...)
	return actions, nil
}

// Attempt returns a snapshot of one attempt.
func (s *Scheduler) Attempt(id AttemptID) (TaskAttempt, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	a, ok := s.attempts[id]
	if !ok {
		return TaskAttempt{}, false
	}
	return *a, true
}

// Epoch returns the current retry generation of a stage.
func (s *Scheduler) Epoch(stage StageID) (AttemptEpoch, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.stages[stage]
	if !ok {
		return 0, false
	}
	return st.epoch, true
}

// StageStatus returns a snapshot of one stage.
func (s *Scheduler) StageStatus(stage StageID) (StageStatus, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.stages[stage]
	if !ok {
		return StageStatus{}, false
	}
	committed, active := 0, 0
	for _, t := range st.tasks {
		if t.committed {
			committed++
		}
		active += len(s.activeAttemptsLocked(t))
	}
	return StageStatus{
		ID:             st.spec.ID,
		Name:           st.spec.Name,
		Epoch:          st.epoch,
		Failures:       st.failures,
		MaxFailures:    s.maxFailuresLocked(st),
		Done:           st.done,
		Committed:      committed,
		Partitions:     len(st.tasks),
		ActiveAttempts: active,
	}, true
}

// TaskStatus returns a snapshot of one task.
func (s *Scheduler) TaskStatus(stage StageID, partition PartitionID) (TaskStatus, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	st, ok := s.stages[stage]
	if !ok || int(partition) < 0 || int(partition) >= len(st.tasks) {
		return TaskStatus{}, false
	}
	t := st.tasks[partition]
	return TaskStatus{
		Task:                t.id,
		Epoch:               st.epoch,
		Committed:           t.committed,
		CommittedAttempt:    t.committedAttempt,
		Attempts:            append([]AttemptID(nil), t.attempts...),
		ActiveAttempts:      s.activeAttemptsLocked(t),
		FailedAttempts:      t.failureCount,
		SpeculativeAttempts: t.specCount,
	}, true
}

func (s *Scheduler) lookupAttemptLocked(id AttemptID) (*TaskAttempt, *stageState, error) {
	a, ok := s.attempts[id]
	if !ok {
		return nil, nil, fmt.Errorf("%w: %d", ErrUnknownAttempt, id)
	}
	st, ok := s.stages[a.Task.Stage]
	if !ok {
		return nil, nil, fmt.Errorf("%w: %d", ErrUnknownStage, a.Task.Stage)
	}
	return a, st, nil
}

func (s *Scheduler) maxFailuresLocked(st *stageState) int {
	if st.spec.MaxFailures > 0 {
		return st.spec.MaxFailures
	}
	return s.opts.MaxStageFailures
}

func (s *Scheduler) scheduleReadyLocked(now time.Time) []Action {
	if s.state != JobRunning {
		return nil
	}
	var actions []Action
	for _, id := range s.order {
		st := s.stages[id]
		if st.done || !s.parentsDoneLocked(st) {
			continue
		}
		for _, t := range st.tasks {
			if t.committed || len(s.activeAttemptsLocked(t)) > 0 {
				continue
			}
			action := s.launchAttemptLocked(t, false, now)
			actions = append(actions, action)
		}
	}
	return actions
}

func (s *Scheduler) parentsDoneLocked(st *stageState) bool {
	for _, parent := range st.parents {
		if !s.stages[parent].done {
			return false
		}
	}
	return true
}

func (s *Scheduler) launchAttemptLocked(t *taskState, speculative bool, now time.Time) Action {
	st := s.stages[t.id.Stage]
	id := s.nextAttempt
	s.nextAttempt++

	a := &TaskAttempt{
		ID:          id,
		Task:        t.id,
		Epoch:       st.epoch,
		State:       AttemptPending,
		Speculative: speculative,
		CreatedAt:   now,
	}
	s.attempts[id] = a
	t.attempts = append(t.attempts, id)
	t.active = append(t.active, id)
	s.stats.Launches++
	if speculative {
		t.specCount++
		t.lastSpeculation = now
		s.stats.SpeculativeLaunches++
	}
	return Action{
		Kind: ActionLaunch,
		Launch: &LaunchDirective{
			Attempt:     id,
			Task:        t.id,
			Epoch:       st.epoch,
			Speculative: speculative,
		},
	}
}

func (s *Scheduler) activeAttemptsLocked(t *taskState) []AttemptID {
	out := make([]AttemptID, 0, len(t.active))
	for _, id := range t.active {
		if a := s.attempts[id]; a != nil && !a.State.Terminal() {
			out = append(out, id)
		}
	}
	return out
}

func (s *Scheduler) hasActiveSpeculativeLocked(t *taskState) bool {
	for _, id := range t.active {
		a := s.attempts[id]
		if a != nil && a.Speculative && !a.State.Terminal() {
			return true
		}
	}
	return false
}

func (s *Scheduler) killAttemptLocked(a *TaskAttempt, reason string, now time.Time) *Action {
	if a.State.Terminal() {
		return nil
	}
	a.State = AttemptKilled
	a.FinishedAt = now
	a.Reason = reason
	s.stats.Kills++
	return &Action{
		Kind: ActionKill,
		Kill: &KillDirective{
			Attempt:  a.ID,
			Task:     a.Task,
			Epoch:    a.Epoch,
			Executor: a.Executor,
			Reason:   reason,
		},
	}
}

func (s *Scheduler) killTaskDuplicatesLocked(t *taskState, keep AttemptID, reason string, now time.Time) []Action {
	var actions []Action
	for _, id := range t.active {
		if id == keep {
			continue
		}
		a := s.attempts[id]
		if a == nil || a.State.Terminal() {
			continue
		}
		if kill := s.killAttemptLocked(a, reason, now); kill != nil {
			actions = append(actions, *kill)
		}
	}
	return actions
}

func (s *Scheduler) invalidateStaleAttemptLocked(a *TaskAttempt, reason string, now time.Time) []Action {
	if a.State.Terminal() {
		return nil
	}
	if kill := s.killAttemptLocked(a, reason, now); kill != nil {
		return []Action{*kill}
	}
	return nil
}

func (s *Scheduler) onAttemptFailedLocked(a *TaskAttempt, reason string, now time.Time) []Action {
	a.State = AttemptFailed
	a.FinishedAt = now
	a.Reason = reason

	st := s.stages[a.Task.Stage]
	t := st.tasks[a.Task.Partition]
	if !a.Speculative {
		t.failureCount++
	}
	if t.committed || len(s.activeAttemptsLocked(t)) > 0 {
		return nil
	}
	if t.failureCount >= s.opts.MaxTaskFailures {
		return s.retryStageLocked(st, reason, now)
	}
	return s.scheduleReadyLocked(now)
}

func (s *Scheduler) retryStageLocked(st *stageState, reason string, now time.Time) []Action {
	st.failures++
	s.stats.StageRetries++
	if st.failures > s.maxFailuresLocked(st) {
		return s.abortJobLocked(fmt.Sprintf("stage %d exceeded max failures: %s", st.spec.ID, reason), now)
	}

	st.epoch++
	st.done = false
	s.tracker.InvalidateAll(st.spec.ID)

	var actions []Action
	for _, t := range st.tasks {
		t.committed = false
		t.committedAttempt = 0
		t.failureCount = 0
		t.specCount = 0
		t.lastSpeculation = time.Time{}
		actions = append(actions, s.killTaskDuplicatesLocked(t, 0, "stage retry: "+reason, now)...)
	}
	actions = append(actions, s.scheduleReadyLocked(now)...)
	return actions
}

// recomputeStageLocked starts one new stage generation and invalidates exactly
// the supplied partitions. All in-flight attempts from the old generation are
// fenced because their epoch is now stale. Uncommitted tasks are relaunched in
// the new generation; committed unaffected outputs remain valid.
func (s *Scheduler) recomputeStageLocked(st *stageState, partitions []PartitionID, reason string, now time.Time) []Action {
	st.failures++
	s.stats.StageRetries++
	if st.failures > s.maxFailuresLocked(st) {
		return s.abortJobLocked(fmt.Sprintf("stage %d exceeded max failures: %s", st.spec.ID, reason), now)
	}

	st.epoch++
	st.done = false
	for _, p := range partitions {
		t := st.tasks[p]
		if t.committed {
			t.committed = false
			t.committedAttempt = 0
			s.tracker.Invalidate(st.spec.ID, p)
		}
		t.failureCount = 0
	}

	var actions []Action
	for _, t := range st.tasks {
		actions = append(actions, s.killTaskDuplicatesLocked(t, 0, "stage recompute: "+reason, now)...)
		if !t.committed {
			t.failureCount = 0
			t.specCount = 0
			t.lastSpeculation = time.Time{}
		}
	}
	actions = append(actions, s.scheduleReadyLocked(now)...)
	return actions
}

func (s *Scheduler) abortJobLocked(reason string, now time.Time) []Action {
	if s.state == JobAborted {
		return nil
	}
	s.state = JobAborted
	s.stats.Aborts++

	var actions []Action
	for _, id := range s.order {
		st := s.stages[id]
		for _, t := range st.tasks {
			actions = append(actions, s.killTaskDuplicatesLocked(t, 0, "job aborted: "+reason, now)...)
		}
	}
	actions = append(actions, Action{Kind: ActionJobAborted, Reason: reason})
	return actions
}

func (s *Scheduler) advanceLocked(now time.Time) []Action {
	var actions []Action
	for {
		changed := false
		for _, id := range s.order {
			st := s.stages[id]
			if st.done || !s.stageCommittedLocked(st) {
				continue
			}
			st.done = true
			changed = true
			for _, t := range st.tasks {
				actions = append(actions, s.killTaskDuplicatesLocked(t, 0, "stage complete", now)...)
			}
		}
		if !changed {
			break
		}
	}
	actions = append(actions, s.scheduleReadyLocked(now)...)
	if s.state == JobRunning && s.allStagesDoneLocked() {
		s.state = JobSucceeded
		actions = append(actions, Action{Kind: ActionJobSucceeded, Reason: "all stages complete"})
	}
	return actions
}

func (s *Scheduler) stageCommittedLocked(st *stageState) bool {
	for _, t := range st.tasks {
		if !t.committed {
			return false
		}
	}
	return true
}

func (s *Scheduler) allStagesDoneLocked() bool {
	for _, id := range s.order {
		if !s.stages[id].done {
			return false
		}
	}
	return true
}

func (s *Scheduler) resolveFetchPartitionsLocked(st *stageState, ev FetchFailed) ([]PartitionID, error) {
	if len(ev.MissingPartitions) > 0 {
		seen := make(map[PartitionID]bool, len(ev.MissingPartitions))
		out := make([]PartitionID, 0, len(ev.MissingPartitions))
		for _, p := range ev.MissingPartitions {
			if int(p) < 0 || int(p) >= len(st.tasks) {
				return nil, fmt.Errorf("%w: stage %d partition %d", ErrInvalidPartition, st.spec.ID, p)
			}
			if seen[p] {
				continue
			}
			seen[p] = true
			out = append(out, p)
		}
		sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
		return out, nil
	}
	if ev.Executor != "" {
		return s.tracker.OutputsOnExecutor(st.spec.ID, ev.Executor), nil
	}
	return nil, ErrMissingFetchInfo
}
