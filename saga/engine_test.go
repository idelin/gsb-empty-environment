package saga

import (
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"sync"
	"sync/atomic"
	"testing"
)

var errSimulatedCrash = errors.New("simulated process crash")

type failSuccessJournal struct {
	Journal
	failed atomic.Bool
}

func (j *failSuccessJournal) Append(ctx context.Context, record Record) error {
	if record.Type == EventStepSucceeded && record.StepID == "fanout/in-doubt" && j.failed.CompareAndSwap(false, true) {
		return errSimulatedCrash
	}
	return j.Journal.Append(ctx, record)
}

func newTestJournal(t *testing.T) *FileJournal {
	t.Helper()
	journal, err := NewFileJournal(filepath.Join(t.TempDir(), "wal"))
	if err != nil {
		t.Fatalf("NewFileJournal: %v", err)
	}
	return journal
}

func TestFileJournalRepairsTornTailBeforeAppend(t *testing.T) {
	journal := newTestJournal(t)
	ctx := context.Background()
	runID := "torn-run"
	first := Record{Version: recordVersion, Seq: 1, SagaID: runID, Definition: "def", Type: EventSagaStarted}
	if err := journal.Append(ctx, first); err != nil {
		t.Fatalf("append first: %v", err)
	}
	path := journal.path(runID)
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_APPEND, 0o600)
	if err != nil {
		t.Fatalf("open for torn write: %v", err)
	}
	if _, err := f.Write([]byte(`{"version":1,"seq":2`)); err != nil {
		t.Fatalf("write torn tail: %v", err)
	}
	if err := f.Close(); err != nil {
		t.Fatalf("close torn tail: %v", err)
	}
	records, err := journal.Load(ctx, runID)
	if err != nil {
		t.Fatalf("load with torn tail: %v", err)
	}
	if len(records) != 1 || records[0] != first {
		t.Fatalf("records with torn tail = %+v, want only first record", records)
	}

	second := Record{Version: recordVersion, Seq: 2, SagaID: runID, Definition: "def", Type: EventSagaCommitted}
	if err := journal.Append(ctx, second); err != nil {
		t.Fatalf("append after torn tail: %v", err)
	}
	records, err = journal.Load(ctx, runID)
	if err != nil {
		t.Fatalf("load after repair: %v", err)
	}
	if len(records) != 2 || records[0] != first || records[1] != second {
		t.Fatalf("records after repair = %+v, want first and second", records)
	}
}

func retry(count int) RetryPolicy {
	return RetryPolicy{MaxAttempts: count}
}

func successPaths(history []Record) []string {
	var paths []string
	for _, record := range history {
		if record.Type == EventStepSucceeded {
			paths = append(paths, record.StepID)
		}
	}
	return paths
}

func reverseStrings(in []string) []string {
	out := make([]string, len(in))
	for i := range in {
		out[len(in)-1-i] = in[i]
	}
	return out
}

func leafNames(paths []string) []string {
	out := make([]string, len(paths))
	for i, path := range paths {
		for j := len(path) - 1; j >= 0; j-- {
			if path[j] == '/' {
				out[i] = path[j+1:]
				break
			}
			if j == 0 {
				out[i] = path
			}
		}
	}
	return out
}

func TestParallelBranchFailureTriggersGlobalReverseCompensation(t *testing.T) {
	journal := newTestJournal(t)

	var mu sync.Mutex
	forwardCalls := make(map[string]int)
	var compensations []string
	recordForward := func(name string) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			forwardCalls[name]++
			return nil
		}
	}
	recordCompensation := func(name string) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			compensations = append(compensations, name)
			return nil
		}
	}

	shipDone := make(chan struct{}, 1)
	notifyDone := make(chan struct{}, 1)

	def := &Definition{
		Name:               "parallel-order",
		ForwardPolicy:      retry(1),
		CompensationPolicy: retry(3),
		Stages: []Stage{
			{
				ID: "prepare",
				Steps: []Step{
					{ID: "inventory", Forward: recordForward("inventory"), Compensate: recordCompensation("inventory")},
					{ID: "payment", Forward: recordForward("payment"), Compensate: recordCompensation("payment")},
				},
			},
			{
				ID:       "fanout",
				Parallel: true,
				Steps: []Step{
					{ID: "ship", Forward: recordForward("ship"), Compensate: recordCompensation("ship")},
					{ID: "notify", Forward: recordForward("notify"), Compensate: recordCompensation("notify")},
					{
						ID: "fulfill",
						Forward: func(context.Context, *Scope) error {
							mu.Lock()
							fc := forwardCalls
							fc["fulfill"]++
							mu.Unlock()
							<-shipDone
							<-notifyDone
							return Permanent(errors.New("warehouse rejected the reservation"))
						},
						Compensate: recordCompensation("fulfill"),
					},
				},
			},
		},
	}

	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type != EventStepSucceeded {
				return nil
			}
			switch record.StepID {
			case "fanout/ship":
				shipDone <- struct{}{}
			case "fanout/notify":
				notifyDone <- struct{}{}
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}

	result, err := engine.Run(context.Background(), "parallel-run", def)
	if err != nil {
		t.Fatalf("Run: %v", err)
	}
	if result.Status != StatusCompensated {
		t.Fatalf("status = %s, want compensated", result.Status)
	}

	expected := reverseStrings(leafNames(successPaths(result.History)))
	if !reflect.DeepEqual(compensations, expected) {
		t.Fatalf("compensation order = %v, want strict reverse of %v", compensations, expected)
	}
	for _, path := range expected {
		if path == "fulfill" {
			t.Fatalf("failed step was compensated: %v", compensations)
		}
	}
	mu.Lock()
	defer mu.Unlock()
	if forwardCalls["fulfill"] != 1 {
		t.Fatalf("fulfill forward calls = %d, want 1", forwardCalls["fulfill"])
	}
	if len(compensations) != 4 {
		t.Fatalf("compensations = %v, want 4 completed steps", compensations)
	}
}

func TestNestedSubSagaCompensatesInGlobalReverseOrder(t *testing.T) {
	journal := newTestJournal(t)

	var mu sync.Mutex
	var compensations []string
	recordCompensation := func(name string) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			compensations = append(compensations, name)
			return nil
		}
	}
	noop := func(context.Context, *Scope) error { return nil }

	oneDone := make(chan struct{}, 1)
	twoDone := make(chan struct{}, 1)
	child := &Definition{
		Name:               "child",
		ForwardPolicy:      retry(1),
		CompensationPolicy: retry(2),
		Stages: []Stage{{
			ID: "childstage",
			Steps: []Step{
				{ID: "one", Forward: noop, Compensate: recordCompensation("one")},
				{ID: "two", Forward: noop, Compensate: recordCompensation("two")},
			},
		}},
	}
	def := &Definition{
		Name:               "nested",
		ForwardPolicy:      retry(1),
		CompensationPolicy: retry(2),
		Stages: []Stage{
			{
				ID: "outer",
				Steps: []Step{
					{ID: "reserve", Forward: noop, Compensate: recordCompensation("reserve")},
				},
			},
			{
				ID:       "fanout",
				Parallel: true,
				Steps: []Step{
					{ID: "child", Saga: child},
					{
						ID: "fail",
						Forward: func(context.Context, *Scope) error {
							<-oneDone
							<-twoDone
							return Permanent(errors.New("branch rejected"))
						},
						Compensate: recordCompensation("fail"),
					},
				},
			},
		},
	}

	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type != EventStepSucceeded {
				return nil
			}
			switch record.StepID {
			case "fanout/child/childstage/one":
				oneDone <- struct{}{}
			case "fanout/child/childstage/two":
				twoDone <- struct{}{}
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}

	result, err := engine.Run(context.Background(), "nested-run", def)
	if err != nil {
		t.Fatalf("Run: %v", err)
	}
	if result.Status != StatusCompensated {
		t.Fatalf("status = %s, want compensated", result.Status)
	}
	expected := reverseStrings(leafNames(successPaths(result.History)))
	if !reflect.DeepEqual(compensations, expected) {
		t.Fatalf("compensation order = %v, want strict reverse of %v", compensations, expected)
	}
}

func TestCrashRecoveryResumesWithoutRepeatingCommittedSteps(t *testing.T) {
	journal := newTestJournal(t)

	var mu sync.Mutex
	calls := make(map[string]int)
	action := func(name string) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			calls[name]++
			return nil
		}
	}
	def := &Definition{
		Name:               "recovery",
		ForwardPolicy:      retry(2),
		CompensationPolicy: retry(2),
		Stages: []Stage{{
			ID: "work",
			Steps: []Step{
				{ID: "a", Forward: action("a"), Compensate: action("undo-a")},
				{ID: "b", Forward: action("b"), Compensate: action("undo-b")},
				{ID: "c", Forward: action("c"), Compensate: action("undo-c")},
				{ID: "d", Forward: action("d"), Compensate: action("undo-d")},
			},
		}},
	}

	var crashed atomic.Bool
	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type == EventStepSucceeded && record.StepID == "work/b" && crashed.CompareAndSwap(false, true) {
				return errSimulatedCrash
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}

	result, err := engine.Run(context.Background(), "recovery-run", def)
	if !errors.Is(err, errSimulatedCrash) {
		t.Fatalf("first Run error = %v, want simulated crash", err)
	}
	if result.Status != StatusRunning {
		t.Fatalf("first status = %s, want running", result.Status)
	}
	mu.Lock()
	if calls["a"] != 1 || calls["b"] != 1 || calls["c"] != 0 || calls["d"] != 0 {
		t.Fatalf("calls after crash = %+v, want a=1 b=1 c=0 d=0", calls)
	}
	mu.Unlock()

	engine, err = NewEngine(journal, Options{})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err = engine.Run(context.Background(), "recovery-run", def)
	if err != nil {
		t.Fatalf("recovery Run: %v", err)
	}
	if result.Status != StatusCommitted {
		t.Fatalf("recovered status = %s, want committed", result.Status)
	}
	mu.Lock()
	defer mu.Unlock()
	if calls["a"] != 1 || calls["b"] != 1 || calls["c"] != 1 || calls["d"] != 1 {
		t.Fatalf("calls after recovery = %+v, want every forward step exactly once", calls)
	}
	if paths := successPaths(result.History); len(paths) != 4 {
		t.Fatalf("success records = %v, want exactly one per step", paths)
	}
}

func TestCrashBetweenPreWriteAndActionRerunsOnce(t *testing.T) {
	journal := newTestJournal(t)
	var calls atomic.Int32
	def := &Definition{
		Name:               "prewrite",
		ForwardPolicy:      retry(2),
		CompensationPolicy: retry(2),
		Stages: []Stage{{
			ID: "work",
			Steps: []Step{{
				ID:         "once",
				Forward:    func(context.Context, *Scope) error { calls.Add(1); return nil },
				Compensate: func(context.Context, *Scope) error { return nil },
			}},
		}},
	}
	var crashed atomic.Bool
	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type == EventStepStarted && crashed.CompareAndSwap(false, true) {
				return errSimulatedCrash
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	if _, err := engine.Run(context.Background(), "prewrite-run", def); !errors.Is(err, errSimulatedCrash) {
		t.Fatalf("first Run error = %v, want simulated crash", err)
	}
	if calls.Load() != 0 {
		t.Fatalf("action ran before crash: calls=%d", calls.Load())
	}

	engine, err = NewEngine(journal, Options{})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err := engine.Run(context.Background(), "prewrite-run", def)
	if err != nil {
		t.Fatalf("recovery Run: %v", err)
	}
	if result.Status != StatusCommitted {
		t.Fatalf("status = %s, want committed", result.Status)
	}
	if calls.Load() != 1 {
		t.Fatalf("action calls = %d, want exactly 1", calls.Load())
	}
}

func TestRecoveryReconcilesInDoubtForwardStepThenCompensatesIt(t *testing.T) {
	base := newTestJournal(t)
	journal := &failSuccessJournal{Journal: base}

	started := make(chan struct{}, 1)
	siblingFailed := make(chan struct{})
	var closeSibling sync.Once
	var sideEffects atomic.Int32
	var compensations atomic.Int32
	noop := func(context.Context, *Scope) error { return nil }
	def := &Definition{
		Name:               "in-doubt",
		ForwardPolicy:      retry(1),
		CompensationPolicy: retry(2),
		Stages: []Stage{{
			ID:       "fanout",
			Parallel: true,
			Steps: []Step{
				{
					ID: "in-doubt",
					Forward: func(context.Context, *Scope) error {
						started <- struct{}{}
						<-siblingFailed
						sideEffects.Add(1)
						return nil
					},
					Compensate: func(context.Context, *Scope) error {
						compensations.Add(1)
						return nil
					},
				},
				{
					ID: "reject",
					Forward: func(context.Context, *Scope) error {
						<-started
						return Permanent(errors.New("sibling rejected"))
					},
					Compensate: noop,
				},
			},
		}},
	}

	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type == EventStepFailed && record.StepID == "fanout/reject" {
				closeSibling.Do(func() { close(siblingFailed) })
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err := engine.Run(context.Background(), "in-doubt-run", def)
	if !errors.Is(err, errSimulatedCrash) {
		t.Fatalf("first Run error = %v, want simulated crash", err)
	}
	if result.Status != StatusRunning {
		t.Fatalf("first status = %s, want running", result.Status)
	}
	if sideEffects.Load() != 1 {
		t.Fatalf("side effects after crash = %d, want 1", sideEffects.Load())
	}

	engine, err = NewEngine(base, Options{})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err = engine.Run(context.Background(), "in-doubt-run", def)
	if err != nil {
		t.Fatalf("recovery Run: %v", err)
	}
	if result.Status != StatusCompensated {
		t.Fatalf("recovered status = %s, want compensated", result.Status)
	}
	if sideEffects.Load() != 2 {
		t.Fatalf("side effects after reconciliation = %d, want 2 (idempotent replay)", sideEffects.Load())
	}
	if compensations.Load() != 1 {
		t.Fatalf("compensations = %d, want 1", compensations.Load())
	}
}

func TestCompensationRetriesAndCrashResumeNeverSkipEarlierSteps(t *testing.T) {
	journal := newTestJournal(t)

	var mu sync.Mutex
	var compensationOrder []string
	compensationCalls := make(map[string]int)
	compensation := func(name string, failures int) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			compensationCalls[name]++
			compensationOrder = append(compensationOrder, name)
			if compensationCalls[name] <= failures {
				return Transient(fmt.Errorf("%s temporary outage", name))
			}
			return nil
		}
	}
	noop := func(context.Context, *Scope) error { return nil }
	def := &Definition{
		Name:               "compensation-retry",
		ForwardPolicy:      retry(1),
		CompensationPolicy: retry(3),
		Stages: []Stage{{
			ID: "work",
			Steps: []Step{
				{ID: "a", Forward: noop, Compensate: compensation("a", 0)},
				{ID: "b", Forward: noop, Compensate: compensation("b", 1)},
				{ID: "c", Forward: noop, Compensate: compensation("c", 1)},
				{
					ID:         "d",
					Forward:    func(context.Context, *Scope) error { return Permanent(errors.New("d rejected")) },
					Compensate: compensation("d", 0),
				},
			},
		}},
	}

	var crashed atomic.Bool
	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type == EventCompensationSucceeded && record.StepID == "work/c" && crashed.CompareAndSwap(false, true) {
				return errSimulatedCrash
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err := engine.Run(context.Background(), "retry-run", def)
	if !errors.Is(err, errSimulatedCrash) {
		t.Fatalf("first Run error = %v, want simulated crash", err)
	}
	if result.Status != StatusCompensating {
		t.Fatalf("first status = %s, want compensating", result.Status)
	}
	mu.Lock()
	if compensationCalls["c"] != 2 || compensationCalls["b"] != 0 || compensationCalls["a"] != 0 {
		t.Fatalf("calls after crash = %+v, want c=2 b=0 a=0", compensationCalls)
	}
	mu.Unlock()

	engine, err = NewEngine(journal, Options{})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err = engine.Run(context.Background(), "retry-run", def)
	if err != nil {
		t.Fatalf("recovery Run: %v", err)
	}
	if result.Status != StatusCompensated {
		t.Fatalf("recovered status = %s, want compensated", result.Status)
	}
	mu.Lock()
	defer mu.Unlock()
	if compensationCalls["c"] != 2 {
		t.Fatalf("c compensation calls = %d, want 2 (no replay after commit)", compensationCalls["c"])
	}
	if compensationCalls["b"] != 2 || compensationCalls["a"] != 1 {
		t.Fatalf("calls after recovery = %+v, want b=2 a=1", compensationCalls)
	}
	wantOrder := []string{"c", "c", "b", "b", "a"}
	if !reflect.DeepEqual(compensationOrder, wantOrder) {
		t.Fatalf("compensation call order = %v, want %v", compensationOrder, wantOrder)
	}
}

func TestPivotBoundaryForbidsRollbackAndRetriesForward(t *testing.T) {
	journal := newTestJournal(t)

	var mu sync.Mutex
	attempts := make(map[string]int)
	var compensations int
	delayedSuccess := func(name string, failures int, failure error) Action {
		return func(context.Context, *Scope) error {
			mu.Lock()
			defer mu.Unlock()
			attempts[name]++
			if attempts[name] <= failures {
				return failure
			}
			return nil
		}
	}
	compensation := func(context.Context, *Scope) error {
		mu.Lock()
		defer mu.Unlock()
		compensations++
		return nil
	}
	def := &Definition{
		Name:               "pivot",
		ForwardPolicy:      retry(4),
		CompensationPolicy: retry(2),
		PivotStep:          "pivot",
		Stages: []Stage{
			{
				ID: "prepare",
				Steps: []Step{{
					ID: "reserve", Forward: func(context.Context, *Scope) error { return nil }, Compensate: compensation,
				}},
			},
			{
				ID: "commit",
				Steps: []Step{{
					ID: "pivot", Forward: func(context.Context, *Scope) error { return nil }, Compensate: compensation,
				}},
			},
			{
				ID: "after",
				Steps: []Step{
					{
						ID:         "postA",
						Forward:    delayedSuccess("postA", 2, Transient(errors.New("post-pivot transient"))),
						Compensate: compensation,
					},
					{
						ID:         "postB",
						Forward:    delayedSuccess("postB", 1, Permanent(errors.New("post-pivot rejection"))),
						Compensate: compensation,
					},
				},
			},
		},
	}

	var crashed atomic.Bool
	engine, err := NewEngine(journal, Options{
		OnRecord: func(record Record) error {
			if record.Type == EventStepSucceeded && record.StepID == "commit/pivot" && crashed.CompareAndSwap(false, true) {
				return errSimulatedCrash
			}
			return nil
		},
	})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err := engine.Run(context.Background(), "pivot-run", def)
	if !errors.Is(err, errSimulatedCrash) {
		t.Fatalf("first Run error = %v, want simulated crash", err)
	}
	if !result.PivotReached {
		t.Fatalf("pivot state was not reconstructed before recovery")
	}

	engine, err = NewEngine(journal, Options{})
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	result, err = engine.Run(context.Background(), "pivot-run", def)
	if err != nil {
		t.Fatalf("recovery Run: %v", err)
	}
	if result.Status != StatusCommitted {
		t.Fatalf("status = %s, want committed", result.Status)
	}
	if !result.PivotReached {
		t.Fatalf("pivot was not reached")
	}

	mu.Lock()
	defer mu.Unlock()
	if compensations != 0 {
		t.Fatalf("compensation calls after pivot = %d, want 0", compensations)
	}
	if attempts["postA"] != 3 || attempts["postB"] != 2 {
		t.Fatalf("post-pivot attempts = %+v, want postA=3 postB=2", attempts)
	}
}
