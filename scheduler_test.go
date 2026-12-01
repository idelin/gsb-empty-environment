package scheduler

import (
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"
)

var testBase = time.Unix(1_700_000_000, 0).UTC()

func mustNew(t *testing.T, job JobSpec, opts Options) *Scheduler {
	t.Helper()
	s, err := New(job, opts)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	return s
}

func launches(actions []Action) []LaunchDirective {
	var out []LaunchDirective
	for _, action := range actions {
		if action.Kind == ActionLaunch && action.Launch != nil {
			out = append(out, *action.Launch)
		}
	}
	return out
}

func kills(actions []Action) []KillDirective {
	var out []KillDirective
	for _, action := range actions {
		if action.Kind == ActionKill && action.Kill != nil {
			out = append(out, *action.Kill)
		}
	}
	return out
}

func hasKind(actions []Action, kind ActionKind) bool {
	for _, action := range actions {
		if action.Kind == kind {
			return true
		}
	}
	return false
}

func launchMap(actions []Action) map[TaskID]LaunchDirective {
	out := make(map[TaskID]LaunchDirective)
	for _, l := range launches(actions) {
		out[l.Task] = l
	}
	return out
}

func mustStart(t *testing.T, s *Scheduler, id AttemptID, executor string, now time.Time) {
	t.Helper()
	if _, err := s.ReportStarted(id, executor, now); err != nil {
		t.Fatalf("ReportStarted(%d): %v", id, err)
	}
}

func mustSucceed(t *testing.T, s *Scheduler, id AttemptID, executor, address string, now time.Time) []Action {
	t.Helper()
	actions, err := s.ReportSuccess(id, OutputLocation{Executor: executor, Address: address}, now)
	if err != nil {
		t.Fatalf("ReportSuccess(%d): %v", id, err)
	}
	return actions
}

func completeAllMaps(t *testing.T, s *Scheduler, launchesByTask map[TaskID]LaunchDirective, partitions int, now time.Time) []Action {
	t.Helper()
	var actions []Action
	for p := 0; p < partitions; p++ {
		l, ok := launchesByTask[TaskID{Stage: 0, Partition: PartitionID(p)}]
		if !ok {
			t.Fatalf("missing launch for map partition %d", p)
		}
		executor := fmt.Sprintf("map-exec-%d", p)
		mustStart(t, s, l.Attempt, executor, now)
		actions = append(actions, mustSucceed(t, s, l.Attempt, executor, fmt.Sprintf("map-addr-%d", p), now)...)
	}
	return actions
}

func TestJobCompletesWithOneOutputPerPartition(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	job := JobSpec{Name: "basic", Stages: []StageSpec{
		{ID: 0, Name: "map", Partitions: 3},
		{ID: 1, Name: "reduce", Partitions: 2, Parents: []StageID{0}},
	}}
	s := mustNew(t, job, opts)

	mapLaunches := launchMap(s.Start(testBase))
	if len(mapLaunches) != 3 {
		t.Fatalf("got %d map launches, want 3", len(mapLaunches))
	}
	afterMaps := completeAllMaps(t, s, mapLaunches, 3, testBase)

	reduceLaunches := launches(afterMaps)
	if len(reduceLaunches) != 2 {
		t.Fatalf("got %d reduce launches, want 2: %+v", len(reduceLaunches), reduceLaunches)
	}
	for i, l := range reduceLaunches {
		mustStart(t, s, l.Attempt, fmt.Sprintf("reduce-exec-%d", i), testBase.Add(10*time.Second))
	}
	var final []Action
	for i, l := range reduceLaunches {
		final = append(final, mustSucceed(t, s, l.Attempt, fmt.Sprintf("reduce-exec-%d", i), fmt.Sprintf("reduce-addr-%d", i), testBase.Add(20*time.Second))...)
	}
	if !hasKind(final, ActionJobSucceeded) {
		t.Fatalf("final actions do not contain job success: %+v", final)
	}
	if s.State() != JobSucceeded {
		t.Fatalf("state = %v, want succeeded", s.State())
	}
	if got := s.Tracker().Count(0); got != 3 {
		t.Fatalf("map outputs = %d, want 3", got)
	}
	if got := s.Tracker().Count(1); got != 2 {
		t.Fatalf("reduce outputs = %d, want 2", got)
	}
	if s.Stats().Commits != 5 {
		t.Fatalf("commits = %d, want 5", s.Stats().Commits)
	}
}

func TestFetchFailedRecomputesOnlyMissingMapPartitionsAndFencesLateReport(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	job := JobSpec{Name: "fetch-failed", Stages: []StageSpec{
		{ID: 0, Name: "map", Partitions: 5},
		{ID: 1, Name: "reduce", Partitions: 2, Parents: []StageID{0}},
	}}
	s := mustNew(t, job, opts)

	mapLaunches := launchMap(s.Start(testBase))
	afterMaps := completeAllMaps(t, s, mapLaunches, 5, testBase)
	reduceLaunches := launches(afterMaps)
	if len(reduceLaunches) != 2 {
		t.Fatalf("got %d reduce launches, want 2", len(reduceLaunches))
	}
	for i, l := range reduceLaunches {
		mustStart(t, s, l.Attempt, fmt.Sprintf("reduce-exec-%d", i), testBase.Add(5*time.Second))
	}

	before := s.Tracker().Snapshot(0)
	oldP1, ok := before[1]
	if !ok {
		t.Fatal("map partition 1 was not committed")
	}
	oldP3, ok := before[3]
	if !ok {
		t.Fatal("map partition 3 was not committed")
	}

	fetchAt := testBase.Add(10 * time.Second)
	actions, err := s.ReportFetchFailed(FetchFailed{
		Reducer:           reduceLaunches[0].Attempt,
		MapStage:          0,
		MissingPartitions: []PartitionID{1, 3},
		Cause:             "disk corruption",
	}, fetchAt)
	if err != nil {
		t.Fatalf("ReportFetchFailed: %v", err)
	}

	relaunched := launches(actions)
	if len(relaunched) != 2 {
		t.Fatalf("got %d map relaunches, want 2: %+v", len(relaunched), relaunched)
	}
	gotTasks := map[TaskID]bool{}
	for _, l := range relaunched {
		gotTasks[l.Task] = true
		if l.Epoch != 2 {
			t.Fatalf("relaunch epoch = %d, want 2", l.Epoch)
		}
	}
	if !gotTasks[TaskID{Stage: 0, Partition: 1}] || !gotTasks[TaskID{Stage: 0, Partition: 3}] || len(gotTasks) != 2 {
		t.Fatalf("relaunched partitions = %+v, want exactly map partitions 1 and 3", gotTasks)
	}

	stage, _ := s.StageStatus(0)
	if stage.Epoch != 2 || stage.Failures != 1 || stage.Done || stage.Committed != 3 {
		t.Fatalf("unexpected map stage status after fetch failure: %+v", stage)
	}
	if s.Tracker().Valid(0, 1) || s.Tracker().Valid(0, 3) {
		t.Fatal("missing map outputs are still marked valid")
	}
	for _, p := range []PartitionID{0, 2, 4} {
		if !s.Tracker().Valid(0, p) {
			t.Fatalf("unaffected map partition %d was invalidated", p)
		}
		if got, _ := s.Tracker().Lookup(0, p); got.Attempt != before[p].Attempt {
			t.Fatalf("unaffected map partition %d changed attempt", p)
		}
	}
	if state, _ := s.Attempt(reduceLaunches[0].Attempt); state.State != AttemptFailed {
		t.Fatalf("fetching reducer state = %v, want failed", state.State)
	}

	// A completion from the previous generation must not resurrect output.
	lateAt := testBase.Add(11 * time.Second)
	_, err = s.ReportSuccess(oldP1.Attempt, OutputLocation{Executor: oldP1.Executor, Address: "stale"}, lateAt)
	if !errors.Is(err, ErrStaleAttempt) {
		t.Fatalf("late old-epoch success error = %v, want ErrStaleAttempt", err)
	}
	if s.Tracker().Valid(0, 1) {
		t.Fatal("stale report committed an invalidated partition")
	}
	if s.Stats().LateReports != 1 {
		t.Fatalf("late reports = %d, want 1", s.Stats().LateReports)
	}

	// Complete the two minimal recompute attempts. The map stage must become
	// complete again and only the failed reduce task should be retried.
	var afterRecompute []Action
	for _, l := range relaunched {
		mustStart(t, s, l.Attempt, "map-recompute", testBase.Add(12*time.Second))
	}
	for _, l := range relaunched {
		afterRecompute = append(afterRecompute, mustSucceed(t, s, l.Attempt, "map-recompute", "recomputed", testBase.Add(13*time.Second))...)
	}
	retriedReducers := launches(afterRecompute)
	if len(retriedReducers) != 1 || retriedReducers[0].Task != (TaskID{Stage: 1, Partition: 0}) {
		t.Fatalf("reduce retries = %+v, want only stage-1/partition-0", retriedReducers)
	}
	if got, _ := s.Tracker().Lookup(0, 1); got.Epoch != 2 || got.Attempt == oldP1.Attempt {
		t.Fatalf("recomputed partition 1 output = %+v, want new epoch-2 attempt", got)
	}
	if got, _ := s.Tracker().Lookup(0, 3); got.Epoch != 2 || got.Attempt == oldP3.Attempt {
		t.Fatalf("recomputed partition 3 output = %+v, want new epoch-2 attempt", got)
	}

	mustStart(t, s, retriedReducers[0].Attempt, "reduce-exec-0", testBase.Add(14*time.Second))
	final := mustSucceed(t, s, retriedReducers[0].Attempt, "reduce-exec-0", "reduce-0", testBase.Add(15*time.Second))
	final = append(final, mustSucceed(t, s, reduceLaunches[1].Attempt, "reduce-exec-1", "reduce-1", testBase.Add(16*time.Second))...)
	if !hasKind(final, ActionJobSucceeded) {
		t.Fatalf("job did not succeed after recovery: %+v", final)
	}
}

func TestStageFailureBudgetAbortsJob(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	opts.MaxStageFailures = 1
	job := JobSpec{Name: "abort", Stages: []StageSpec{
		{ID: 0, Partitions: 2},
		{ID: 1, Partitions: 2, Parents: []StageID{0}},
	}}
	s := mustNew(t, job, opts)

	mapLaunches := launchMap(s.Start(testBase))
	afterMaps := completeAllMaps(t, s, mapLaunches, 2, testBase)
	reduceLaunches := launches(afterMaps)
	for i, l := range reduceLaunches {
		mustStart(t, s, l.Attempt, fmt.Sprintf("reduce-exec-%d", i), testBase.Add(time.Second))
	}

	// Failure one is tolerated.
	actions, err := s.ReportFetchFailed(FetchFailed{
		Reducer:           reduceLaunches[0].Attempt,
		MapStage:          0,
		MissingPartitions: []PartitionID{0},
	}, testBase.Add(2*time.Second))
	if err != nil {
		t.Fatalf("first ReportFetchFailed: %v", err)
	}
	recompute := launches(actions)
	if len(recompute) != 1 {
		t.Fatalf("got %d recompute launches, want 1", len(recompute))
	}
	mustStart(t, s, recompute[0].Attempt, "map-recompute", testBase.Add(3*time.Second))
	afterRecompute := mustSucceed(t, s, recompute[0].Attempt, "map-recompute", "map", testBase.Add(4*time.Second))
	reduceRetry := launches(afterRecompute)
	if len(reduceRetry) != 1 {
		t.Fatalf("got %d reduce retries, want 1", len(reduceRetry))
	}
	mustStart(t, s, reduceRetry[0].Attempt, "reduce-exec-0", testBase.Add(5*time.Second))
	if got, _ := s.Epoch(0); got != 2 {
		t.Fatalf("map epoch = %d, want 2", got)
	}

	// Failure two exceeds maxStageFailures=1 and aborts the whole job.
	actions, err = s.ReportFetchFailed(FetchFailed{
		Reducer:           reduceRetry[0].Attempt,
		MapStage:          0,
		MissingPartitions: []PartitionID{0},
		Cause:             "second failure",
	}, testBase.Add(6*time.Second))
	if err != nil {
		t.Fatalf("second ReportFetchFailed: %v", err)
	}
	if s.State() != JobAborted {
		t.Fatalf("state = %v, want aborted", s.State())
	}
	if !hasKind(actions, ActionJobAborted) {
		t.Fatalf("abort actions do not contain JobAborted: %+v", actions)
	}
	if len(launches(actions)) != 0 {
		t.Fatalf("scheduler launched work after abort: %+v", launches(actions))
	}
	if len(kills(actions)) == 0 {
		t.Fatalf("abort did not ask in-flight attempts to stop: %+v", actions)
	}
	if got := s.Stats().Aborts; got != 1 {
		t.Fatalf("aborts = %d, want 1", got)
	}
	if _, err := s.ReportProgress(reduceRetry[0].Attempt, 0.5, testBase.Add(7*time.Second)); !errors.Is(err, ErrJobFinished) {
		t.Fatalf("report after abort error = %v, want ErrJobFinished", err)
	}
}

func setupSpeculationCase(t *testing.T) (*Scheduler, map[TaskID]LaunchDirective, LaunchDirective) {
	t.Helper()
	opts := DefaultOptions()
	s := mustNew(t, JobSpec{Stages: []StageSpec{{ID: 0, Partitions: 4}}}, opts)
	mapLaunches := launchMap(s.Start(testBase))
	for p := 0; p < 4; p++ {
		mustStart(t, s, mapLaunches[TaskID{Stage: 0, Partition: PartitionID(p)}].Attempt, fmt.Sprintf("exec-%d", p), testBase)
	}
	progressAt := testBase.Add(100 * time.Second)
	for p, progress := range map[PartitionID]float64{0: 0.8, 1: 0.8, 2: 0.8, 3: 0.1} {
		if _, err := s.ReportProgress(mapLaunches[TaskID{Stage: 0, Partition: p}].Attempt, progress, progressAt); err != nil {
			t.Fatalf("ReportProgress(%d): %v", p, err)
		}
	}
	actions := s.Tick(progressAt)
	specs := launches(actions)
	if len(specs) != 1 {
		t.Fatalf("got %d speculative launches, want 1: %+v", len(specs), specs)
	}
	if !specs[0].Speculative || specs[0].Task != (TaskID{Stage: 0, Partition: 3}) {
		t.Fatalf("unexpected speculative launch: %+v", specs[0])
	}
	mustStart(t, s, specs[0].Attempt, "spec-exec", progressAt)
	return s, mapLaunches, specs[0]
}

func TestSpeculativeCommitKillsReplicasAndKeepsSingleOutput(t *testing.T) {
	t.Run("original wins", func(t *testing.T) {
		s, mapLaunches, spec := setupSpeculationCase(t)
		original := mapLaunches[TaskID{Stage: 0, Partition: 3}]

		actions := mustSucceed(t, s, original.Attempt, "exec-3", "original-output", testBase.Add(110*time.Second))
		killActions := kills(actions)
		if len(killActions) != 1 || killActions[0].Attempt != spec.Attempt {
			t.Fatalf("kill directives = %+v, want only speculative attempt %d", killActions, spec.Attempt)
		}
		if state, _ := s.Attempt(spec.Attempt); state.State != AttemptKilled {
			t.Fatalf("speculative attempt state = %v, want killed", state.State)
		}
		if got, _ := s.Tracker().Lookup(0, 3); got.Attempt != original.Attempt {
			t.Fatalf("committed attempt = %d, want original %d", got.Attempt, original.Attempt)
		}
		if _, err := s.ReportSuccess(spec.Attempt, OutputLocation{Executor: "spec-exec", Address: "late"}, testBase.Add(120*time.Second)); !errors.Is(err, ErrTaskAlreadyCommitted) {
			t.Fatalf("losing speculative report error = %v, want ErrTaskAlreadyCommitted", err)
		}
		if got, _ := s.Tracker().Lookup(0, 3); got.Attempt != original.Attempt {
			t.Fatal("late speculative report replaced the committed output")
		}
		if s.Stats().Commits != 1 || s.Stats().DuplicateCommits != 1 {
			t.Fatalf("stats = %+v, want one commit and one duplicate", s.Stats())
		}
	})

	t.Run("speculative wins", func(t *testing.T) {
		s, mapLaunches, spec := setupSpeculationCase(t)
		original := mapLaunches[TaskID{Stage: 0, Partition: 3}]

		actions := mustSucceed(t, s, spec.Attempt, "spec-exec", "spec-output", testBase.Add(110*time.Second))
		killActions := kills(actions)
		if len(killActions) != 1 || killActions[0].Attempt != original.Attempt {
			t.Fatalf("kill directives = %+v, want only original attempt %d", killActions, original.Attempt)
		}
		if got, _ := s.Tracker().Lookup(0, 3); got.Attempt != spec.Attempt {
			t.Fatalf("committed attempt = %d, want speculative %d", got.Attempt, spec.Attempt)
		}
		if _, err := s.ReportSuccess(original.Attempt, OutputLocation{Executor: "exec-3", Address: "late"}, testBase.Add(120*time.Second)); !errors.Is(err, ErrTaskAlreadyCommitted) {
			t.Fatalf("losing original report error = %v, want ErrTaskAlreadyCommitted", err)
		}
	})
}

func TestConcurrentSpeculativeSuccessCommitsExactlyOne(t *testing.T) {
	s, mapLaunches, spec := setupSpeculationCase(t)
	original := mapLaunches[TaskID{Stage: 0, Partition: 3}]

	start := make(chan struct{})
	results := make(chan error, 2)
	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		<-start
		_, err := s.ReportSuccess(original.Attempt, OutputLocation{Executor: "exec-3", Address: "original"}, testBase.Add(110*time.Second))
		results <- err
	}()
	go func() {
		defer wg.Done()
		<-start
		_, err := s.ReportSuccess(spec.Attempt, OutputLocation{Executor: "spec-exec", Address: "spec"}, testBase.Add(110*time.Second))
		results <- err
	}()
	close(start)
	wg.Wait()
	close(results)

	var wins, races int
	for err := range results {
		switch {
		case err == nil:
			wins++
		case errors.Is(err, ErrTaskAlreadyCommitted):
			races++
		default:
			t.Fatalf("unexpected concurrent result: %v", err)
		}
	}
	if wins != 1 || races != 1 {
		t.Fatalf("wins=%d races=%d, want 1/1", wins, races)
	}
	if s.Stats().Commits != 1 || s.Stats().DuplicateCommits != 1 {
		t.Fatalf("stats = %+v, want one commit and one duplicate", s.Stats())
	}
	snapshot := s.Tracker().Snapshot(0)
	if len(snapshot) != 1 {
		t.Fatalf("tracker has %d valid outputs for partition 3, want 1", len(snapshot))
	}
	winner := snapshot[3].Attempt
	if winner != original.Attempt && winner != spec.Attempt {
		t.Fatalf("winner = %d, want one of the racing attempts", winner)
	}
	loser := original.Attempt
	if winner == original.Attempt {
		loser = spec.Attempt
	}
	if state, _ := s.Attempt(loser); state.State != AttemptKilled {
		t.Fatalf("losing attempt state = %v, want killed", state.State)
	}
}

func TestExecutorLossRecomputesOnlyItsMapOutputs(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	job := JobSpec{Stages: []StageSpec{
		{ID: 0, Partitions: 3},
		{ID: 1, Partitions: 2, Parents: []StageID{0}},
	}}
	s := mustNew(t, job, opts)

	mapLaunches := launchMap(s.Start(testBase))
	executors := map[PartitionID]string{0: "exec-a", 1: "exec-a", 2: "exec-b"}
	var afterMaps []Action
	for p := 0; p < 3; p++ {
		l := mapLaunches[TaskID{Stage: 0, Partition: PartitionID(p)}]
		mustStart(t, s, l.Attempt, executors[PartitionID(p)], testBase)
		afterMaps = append(afterMaps, mustSucceed(t, s, l.Attempt, executors[PartitionID(p)], fmt.Sprintf("addr-%d", p), testBase)...)
	}
	reduceLaunches := launches(afterMaps)
	if len(reduceLaunches) != 2 {
		t.Fatalf("got %d reduce launches, want 2", len(reduceLaunches))
	}
	mustStart(t, s, reduceLaunches[0].Attempt, "exec-a", testBase.Add(time.Second))
	mustStart(t, s, reduceLaunches[1].Attempt, "exec-b", testBase.Add(time.Second))

	actions, err := s.ReportExecutorLost("exec-a", testBase.Add(2*time.Second))
	if err != nil {
		t.Fatalf("ReportExecutorLost: %v", err)
	}
	relaunched := launches(actions)
	if len(relaunched) != 2 {
		t.Fatalf("got %d map relaunches, want 2: %+v", len(relaunched), relaunched)
	}
	for _, l := range relaunched {
		if l.Task.Stage != 0 || (l.Task.Partition != 0 && l.Task.Partition != 1) {
			t.Fatalf("unexpected relaunch after executor loss: %+v", l)
		}
	}
	if s.Tracker().Valid(0, 0) || s.Tracker().Valid(0, 1) {
		t.Fatal("outputs on the lost executor remain valid")
	}
	p2, ok := s.Tracker().Lookup(0, 2)
	if !ok || p2.Executor != "exec-b" {
		t.Fatalf("unaffected output = %+v, want on exec-b", p2)
	}
	if state, _ := s.Attempt(reduceLaunches[0].Attempt); state.State != AttemptFailed {
		t.Fatalf("reduce on lost executor state = %v, want failed", state.State)
	}
	if state, _ := s.Attempt(reduceLaunches[1].Attempt); state.State != AttemptRunning {
		t.Fatalf("reduce on healthy executor state = %v, want running", state.State)
	}

	var reduceRetries []LaunchDirective
	for _, l := range relaunched {
		mustStart(t, s, l.Attempt, "map-recompute", testBase.Add(3*time.Second))
		reduceRetries = append(reduceRetries, launches(mustSucceed(t, s, l.Attempt, "map-recompute", "new", testBase.Add(4*time.Second)))...)
	}
	if len(reduceRetries) != 1 || reduceRetries[0].Task != (TaskID{Stage: 1, Partition: 0}) {
		t.Fatalf("reduce retries = %+v, want only partition 0", reduceRetries)
	}
	mustStart(t, s, reduceRetries[0].Attempt, "reduce-exec-0", testBase.Add(5*time.Second))
	final := mustSucceed(t, s, reduceRetries[0].Attempt, "reduce-exec-0", "r0", testBase.Add(6*time.Second))
	final = append(final, mustSucceed(t, s, reduceLaunches[1].Attempt, "exec-b", "r1", testBase.Add(7*time.Second))...)
	if !hasKind(final, ActionJobSucceeded) {
		t.Fatalf("job did not succeed after executor loss recovery: %+v", final)
	}
}

func TestNewRejectsInvalidDAG(t *testing.T) {
	if _, err := New(JobSpec{}, DefaultOptions()); !errors.Is(err, ErrInvalidJob) {
		t.Fatalf("empty job error = %v, want ErrInvalidJob", err)
	}

	_, err := New(JobSpec{Stages: []StageSpec{
		{ID: 0, Partitions: 1, Parents: []StageID{1}},
		{ID: 1, Partitions: 1, Parents: []StageID{0}},
	}}, DefaultOptions())
	if !errors.Is(err, ErrInvalidJob) {
		t.Fatalf("cycle error = %v, want ErrInvalidJob", err)
	}

	_, err = New(JobSpec{Stages: []StageSpec{
		{ID: 0, Partitions: 1, Parents: []StageID{42}},
	}}, DefaultOptions())
	if !errors.Is(err, ErrInvalidJob) {
		t.Fatalf("missing parent error = %v, want ErrInvalidJob", err)
	}

	_, err = New(JobSpec{Stages: []StageSpec{{ID: 0, Partitions: 0}}}, DefaultOptions())
	if !errors.Is(err, ErrInvalidJob) {
		t.Fatalf("zero partition error = %v, want ErrInvalidJob", err)
	}
}

func TestTaskFailureBudgetEscalatesToStageRetry(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	opts.MaxTaskFailures = 2
	opts.MaxStageFailures = 2
	s := mustNew(t, JobSpec{Stages: []StageSpec{{ID: 0, Partitions: 2}}}, opts)

	firstLaunches := launchMap(s.Start(testBase))
	p0 := firstLaunches[TaskID{Stage: 0, Partition: 0}]
	p1 := firstLaunches[TaskID{Stage: 0, Partition: 1}]
	mustStart(t, s, p0.Attempt, "exec-0", testBase)
	mustStart(t, s, p1.Attempt, "exec-1", testBase)

	actions, err := s.ReportFailure(p0.Attempt, "worker crashed", testBase.Add(time.Second))
	if err != nil {
		t.Fatalf("first ReportFailure: %v", err)
	}
	retries := launches(actions)
	if len(retries) != 1 || retries[0].Task != p0.Task || retries[0].Epoch != 1 {
		t.Fatalf("first task retry = %+v, want p0 in epoch 1", retries)
	}
	mustStart(t, s, retries[0].Attempt, "exec-0b", testBase.Add(2*time.Second))

	actions, err = s.ReportFailure(retries[0].Attempt, "worker crashed again", testBase.Add(3*time.Second))
	if err != nil {
		t.Fatalf("second ReportFailure: %v", err)
	}
	stageRetryLaunches := launches(actions)
	if len(stageRetryLaunches) != 2 {
		t.Fatalf("stage retry launches = %+v, want both partitions", stageRetryLaunches)
	}
	for _, l := range stageRetryLaunches {
		if l.Epoch != 2 {
			t.Fatalf("stage retry launch epoch = %d, want 2", l.Epoch)
		}
	}
	if got := kills(actions); len(got) != 1 || got[0].Attempt != p1.Attempt {
		t.Fatalf("stage retry kills = %+v, want the old p1 attempt", got)
	}
	stage, _ := s.StageStatus(0)
	if stage.Epoch != 2 || stage.Failures != 1 {
		t.Fatalf("stage status = %+v, want epoch 2 with one failure", stage)
	}
	if state, _ := s.Attempt(p1.Attempt); state.State != AttemptKilled {
		t.Fatalf("old p1 attempt state = %v, want killed", state.State)
	}
}

func TestFetchFailureValidation(t *testing.T) {
	opts := DefaultOptions()
	opts.Speculation.Disabled = true
	s := mustNew(t, JobSpec{Stages: []StageSpec{
		{ID: 0, Partitions: 1},
		{ID: 1, Partitions: 1, Parents: []StageID{0}},
	}}, opts)

	mapLaunches := launchMap(s.Start(testBase))
	afterMaps := completeAllMaps(t, s, mapLaunches, 1, testBase)
	reducer := launches(afterMaps)[0]
	mustStart(t, s, reducer.Attempt, "reduce-exec", testBase.Add(time.Second))

	if _, err := s.ReportFetchFailed(FetchFailed{Reducer: reducer.Attempt, MapStage: 0}, testBase.Add(2*time.Second)); !errors.Is(err, ErrMissingFetchInfo) {
		t.Fatalf("missing fetch info error = %v, want ErrMissingFetchInfo", err)
	}
	if _, err := s.ReportFetchFailed(FetchFailed{
		Reducer:           reducer.Attempt,
		MapStage:          0,
		MissingPartitions: []PartitionID{9},
	}, testBase.Add(3*time.Second)); !errors.Is(err, ErrInvalidPartition) {
		t.Fatalf("invalid partition error = %v, want ErrInvalidPartition", err)
	}
	if state, _ := s.Attempt(reducer.Attempt); state.State != AttemptRunning {
		t.Fatalf("reducer state changed after rejected reports: %v", state.State)
	}
}
