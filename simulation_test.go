package scheduler

import (
	"errors"
	"fmt"
	"sort"
	"testing"
	"time"
)

type simEventKind int

const (
	evProgress simEventKind = iota
	evComplete
	evFetchFailed
	evStaleSuccess
)

type simEvent struct {
	at       time.Time
	seq      int
	kind     simEventKind
	attempt  AttemptID
	progress float64
}

// deterministicSimulator drives a Scheduler with a virtual clock. Durations and
// injected faults are fixed, so the run is completely reproducible.
type deterministicSimulator struct {
	t   *testing.T
	s   *Scheduler
	now time.Time

	events []simEvent
	seq    int

	launches       map[TaskID][]LaunchDirective
	firstAttempt   map[TaskID]AttemptID
	attemptExec    map[AttemptID]string
	rejected       int
	staleFetchSeen bool
}

func newDeterministicSimulator(t *testing.T, s *Scheduler) *deterministicSimulator {
	t.Helper()
	return &deterministicSimulator{
		t:            t,
		s:            s,
		now:          testBase,
		launches:     make(map[TaskID][]LaunchDirective),
		firstAttempt: make(map[TaskID]AttemptID),
		attemptExec:  make(map[AttemptID]string),
	}
}

func (sim *deterministicSimulator) push(ev simEvent) {
	sim.seq++
	ev.seq = sim.seq
	sim.events = append(sim.events, ev)
}

func (sim *deterministicSimulator) run() {
	for len(sim.events) > 0 {
		sort.Slice(sim.events, func(i, j int) bool {
			if sim.events[i].at.Equal(sim.events[j].at) {
				return sim.events[i].seq < sim.events[j].seq
			}
			return sim.events[i].at.Before(sim.events[j].at)
		})
		at := sim.events[0].at
		n := 0
		for n < len(sim.events) && sim.events[n].at.Equal(at) {
			n++
		}
		batch := append([]simEvent(nil), sim.events[:n]...)
		sim.events = sim.events[n:]
		sim.now = at

		progressSeen := false
		for _, ev := range batch {
			switch ev.kind {
			case evProgress:
				if sim.reportProgress(ev) {
					progressSeen = true
				}
			case evComplete:
				sim.reportComplete(ev.attempt)
			case evFetchFailed:
				sim.reportFetchFailed(ev.attempt)
			case evStaleSuccess:
				sim.reportStaleSuccess(ev.attempt)
			}
			if sim.s.State() != JobRunning {
				break
			}
		}
		if progressSeen && sim.s.State() == JobRunning {
			sim.handle(sim.s.Tick(at))
		}
		if sim.s.State() == JobSucceeded || sim.s.State() == JobAborted {
			return
		}
	}
}

func (sim *deterministicSimulator) handle(actions []Action) {
	for _, action := range actions {
		switch action.Kind {
		case ActionLaunch:
			sim.start(*action.Launch)
		case ActionKill:
			// The virtual executor keeps its scheduled completion event. That
			// deliberately exercises the scheduler's late-report fencing.
		case ActionJobSucceeded:
			// State is checked by the event loop.
		case ActionJobAborted:
			sim.t.Fatalf("unexpected job abort: %s", action.Reason)
		}
	}
}

func (sim *deterministicSimulator) start(launch LaunchDirective) {
	executor := fmt.Sprintf("exec-s%d-p%d", launch.Task.Stage, launch.Task.Partition)
	if launch.Speculative {
		executor += "-spec"
	}
	if _, err := sim.s.ReportStarted(launch.Attempt, executor, sim.now); err != nil {
		sim.t.Fatalf("ReportStarted(%d): %v", launch.Attempt, err)
	}
	sim.attemptExec[launch.Attempt] = executor
	sim.launches[launch.Task] = append(sim.launches[launch.Task], launch)
	if _, ok := sim.firstAttempt[launch.Task]; !ok {
		sim.firstAttempt[launch.Task] = launch.Attempt
	}

	duration := 100 * time.Second
	if launch.Task.Stage == 1 {
		duration = 200 * time.Second
	}
	if launch.Task.Stage == 0 && launch.Task.Partition == 3 && !launch.Speculative {
		duration = 1000 * time.Second
	}

	sim.push(simEvent{at: sim.now.Add(duration), kind: evComplete, attempt: launch.Attempt})
	for elapsed := 40 * time.Second; elapsed < duration; elapsed += 40 * time.Second {
		progress := float64(elapsed) / float64(duration)
		sim.push(simEvent{
			at:       sim.now.Add(elapsed),
			kind:     evProgress,
			attempt:  launch.Attempt,
			progress: progress,
		})
	}
}

func (sim *deterministicSimulator) reportProgress(ev simEvent) bool {
	attempt, ok := sim.s.Attempt(ev.attempt)
	if !ok || attempt.State != AttemptRunning {
		return false
	}
	_, err := sim.s.ReportProgress(ev.attempt, ev.progress, ev.at)
	if err == nil {
		return true
	}
	if errors.Is(err, ErrAttemptTerminal) || errors.Is(err, ErrStaleAttempt) {
		return false
	}
	sim.t.Fatalf("ReportProgress(%d): %v", ev.attempt, err)
	return false
}

func (sim *deterministicSimulator) reportComplete(attempt AttemptID) {
	if sim.s.State() != JobRunning {
		return
	}
	executor := sim.attemptExec[attempt]
	actions, err := sim.s.ReportSuccess(attempt, OutputLocation{
		Executor: executor,
		Address:  fmt.Sprintf("output-%d", attempt),
	}, sim.now)
	if err != nil {
		if errors.Is(err, ErrTaskAlreadyCommitted) ||
			errors.Is(err, ErrAttemptTerminal) ||
			errors.Is(err, ErrStaleAttempt) ||
			errors.Is(err, ErrJobFinished) {
			sim.rejected++
			return
		}
		sim.t.Fatalf("ReportSuccess(%d): %v", attempt, err)
	}
	sim.handle(actions)
}

func (sim *deterministicSimulator) reportFetchFailed(reducer AttemptID) {
	if sim.s.State() != JobRunning {
		return
	}
	actions, err := sim.s.ReportFetchFailed(FetchFailed{
		Reducer:           reducer,
		MapStage:          0,
		MissingPartitions: []PartitionID{1},
		Cause:             "injected disk corruption",
	}, sim.now)
	if err != nil {
		sim.t.Fatalf("ReportFetchFailed: %v", err)
	}
	sim.handle(actions)

	if !sim.staleFetchSeen {
		sim.staleFetchSeen = true
		old := sim.firstAttempt[TaskID{Stage: 0, Partition: 1}]
		sim.push(simEvent{at: sim.now.Add(50 * time.Second), kind: evStaleSuccess, attempt: old})
	}
}

func (sim *deterministicSimulator) reportStaleSuccess(attempt AttemptID) {
	if sim.s.State() != JobRunning {
		return
	}
	_, err := sim.s.ReportSuccess(attempt, OutputLocation{
		Executor: sim.attemptExec[attempt],
		Address:  "stale-output",
	}, sim.now)
	if !errors.Is(err, ErrStaleAttempt) {
		sim.t.Fatalf("late old-epoch success error = %v, want ErrStaleAttempt", err)
	}
	sim.rejected++
}

func TestDeterministicFaultAndLongTailSimulation(t *testing.T) {
	opts := DefaultOptions()
	job := JobSpec{Name: "fault-longtail", Stages: []StageSpec{
		{ID: 0, Name: "map", Partitions: 4},
		{ID: 1, Name: "reduce", Partitions: 2, Parents: []StageID{0}},
	}}
	s := mustNew(t, job, opts)

	sim := newDeterministicSimulator(t, s)
	sim.handle(s.Start(sim.now))

	// The reducer that hits the injected fetch failure is the first reduce
	// task launched by the simulation. Schedule the fault when it starts.
	sim.tickUntilStageOneStarted()

	sim.run()

	if s.State() != JobSucceeded {
		t.Fatalf("state = %v, want succeeded", s.State())
	}
	if s.Stats().SpeculativeLaunches != 1 {
		t.Fatalf("speculative launches = %d, want 1", s.Stats().SpeculativeLaunches)
	}
	if got := len(sim.launches[TaskID{Stage: 0, Partition: 3}]); got != 2 {
		t.Fatalf("long-tail map partition launches = %d, want original + speculative", got)
	}
	if got := len(sim.launches[TaskID{Stage: 0, Partition: 1}]); got != 2 {
		t.Fatalf("faulty map partition launches = %d, want original + one recompute", got)
	}
	for _, p := range []PartitionID{0, 2} {
		if got := len(sim.launches[TaskID{Stage: 0, Partition: p}]); got != 1 {
			t.Fatalf("unaffected map partition %d launches = %d, want 1", p, got)
		}
	}

	mapStatus, _ := s.StageStatus(0)
	if mapStatus.Epoch != 2 || mapStatus.Failures != 1 {
		t.Fatalf("map stage status = %+v, want epoch 2 with one failure", mapStatus)
	}
	if got, _ := s.Tracker().Lookup(0, 1); got.Epoch != 2 {
		t.Fatalf("faulty map partition output = %+v, want epoch 2", got)
	}
	if got, _ := s.Tracker().Lookup(0, 3); got.Attempt != sim.launches[TaskID{Stage: 0, Partition: 3}][1].Attempt {
		t.Fatalf("long-tail output came from attempt %d, want speculative attempt %d",
			got.Attempt, sim.launches[TaskID{Stage: 0, Partition: 3}][1].Attempt)
	}
	originalP3 := sim.launches[TaskID{Stage: 0, Partition: 3}][0].Attempt
	if state, _ := s.Attempt(originalP3); state.State != AttemptKilled {
		t.Fatalf("original long-tail attempt state = %v, want killed", state.State)
	}

	if s.Stats().FetchFailures != 1 {
		t.Fatalf("fetch failures = %d, want 1", s.Stats().FetchFailures)
	}
	if s.Stats().LateReports < 1 || sim.rejected < 1 {
		t.Fatalf("late report isolation not exercised: late=%d rejected=%d", s.Stats().LateReports, sim.rejected)
	}
	if s.Tracker().Count(0) != 4 || s.Tracker().Count(1) != 2 {
		t.Fatalf("tracker counts = %d/%d, want 4/2", s.Tracker().Count(0), s.Tracker().Count(1))
	}
	if s.Stats().Commits != 7 {
		t.Fatalf("commits = %d, want 7 (four maps, one map recompute, two reduces)", s.Stats().Commits)
	}
}

// tickUntilStageOneStarted advances the simulation until the first reducer is
// launched, then installs the deterministic fetch-failure event. It stops
// before running the reducer so the fault can be attached to its attempt.
func (sim *deterministicSimulator) tickUntilStageOneStarted() {
	for len(sim.events) > 0 {
		sort.Slice(sim.events, func(i, j int) bool {
			if sim.events[i].at.Equal(sim.events[j].at) {
				return sim.events[i].seq < sim.events[j].seq
			}
			return sim.events[i].at.Before(sim.events[j].at)
		})
		at := sim.events[0].at
		n := 0
		for n < len(sim.events) && sim.events[n].at.Equal(at) {
			n++
		}
		batch := append([]simEvent(nil), sim.events[:n]...)
		sim.events = sim.events[n:]
		sim.now = at

		progressSeen := false
		for _, ev := range batch {
			switch ev.kind {
			case evProgress:
				if sim.reportProgress(ev) {
					progressSeen = true
				}
			case evComplete:
				sim.reportComplete(ev.attempt)
			}
			if sim.s.State() != JobRunning {
				sim.t.Fatalf("job stopped before reduce stage started: %v", sim.s.State())
			}
		}
		if progressSeen {
			sim.handle(sim.s.Tick(at))
		}
		if len(sim.launches[TaskID{Stage: 1, Partition: 0}]) > 0 {
			reducer := sim.launches[TaskID{Stage: 1, Partition: 0}][0].Attempt
			sim.push(simEvent{at: at.Add(20 * time.Second), kind: evFetchFailed, attempt: reducer})
			return
		}
	}
	sim.t.Fatal("reduce stage never started")
}
