package workflow_test

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	workflow "prescreen.local/ps-2d02c46368"
)

func mustState(t *testing.T, engine *workflow.Engine, name string, want workflow.NodeState) {
	t.Helper()
	if got := engine.State(name); got != want {
		t.Fatalf("state of %s = %s, want %s", name, got, want)
	}
}

func waitFor(t *testing.T, channel <-chan struct{}, label string) {
	t.Helper()
	select {
	case <-channel:
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %s", label)
	}
}

func waitForRun(t *testing.T, done <-chan error, label string) error {
	t.Helper()
	select {
	case err := <-done:
		return err
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %s", label)
		return nil
	}
}

func TestSkippedAndOmittedPropagateDifferentSemantics(t *testing.T) {
	spec := &workflow.Workflow{
		Name:        "diamond-semantics",
		Parallelism: 4,
		Nodes: []workflow.Node{
			{Name: "A"},
			{Name: "B", Dependencies: []string{"A"}, When: "false"},
			{Name: "C", Dependencies: []string{"A"}},
			{
				Name:                 "joinExplicit",
				Dependencies:         []string{"B", "C"},
				DependencyExpression: "B.Skipped || C.Failed",
			},
			{
				Name:                 "joinTolerated",
				Dependencies:         []string{"B", "C"},
				DependencyExpression: "B.Skipped || C.Succeeded",
			},
			{
				Name:                 "joinConditionalSkipped",
				Dependencies:         []string{"A", "B"},
				DependencyExpression: "A.Succeeded || B.Skipped",
			},
			{
				Name:                 "joinSkippedOnly",
				Dependencies:         []string{"B", "C"},
				DependencyExpression: "B.Skipped",
			},
			{Name: "joinDefault", Dependencies: []string{"B", "C"}},
			{Name: "afterOmitted", Dependencies: []string{"joinDefault"}},
			{Name: "afterSkipped", Dependencies: []string{"B"}},
			{Name: "afterC", Dependencies: []string{"C"}},
			{
				Name:                 "joinConditionalOmitted",
				Dependencies:         []string{"A", "afterC"},
				DependencyExpression: "A.Succeeded || afterC.Skipped",
			},
			{
				Name:                 "joinToleratesOmitted",
				Dependencies:         []string{"A", "afterC"},
				DependencyExpression: "A.Succeeded || afterC.Omitted",
			},
		},
	}
	executor := workflow.ExecutorFunc(func(_ context.Context, task workflow.Task) (interface{}, error) {
		if task.NodeName == "C" {
			return nil, errors.New("C failed")
		}
		if task.NodeName == "B" {
			t.Errorf("B must not execute when its when-expression is false")
		}
		return task.NodeName + "-ok", nil
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	runErr := engine.Run(context.Background())
	var executionErr *workflow.ExecutionError
	if !errors.As(runErr, &executionErr) || len(executionErr.Failed) != 1 || executionErr.Failed[0] != "C" {
		t.Fatalf("Run error = %v, want one failed node C", runErr)
	}

	mustState(t, engine, "A", workflow.Succeeded)
	mustState(t, engine, "B", workflow.Skipped)
	mustState(t, engine, "C", workflow.Failed)
	mustState(t, engine, "joinExplicit", workflow.Succeeded)
	mustState(t, engine, "joinTolerated", workflow.Omitted)
	mustState(t, engine, "joinConditionalSkipped", workflow.Succeeded)
	mustState(t, engine, "joinSkippedOnly", workflow.Omitted)
	mustState(t, engine, "joinDefault", workflow.Omitted)
	mustState(t, engine, "afterOmitted", workflow.Omitted)
	mustState(t, engine, "afterSkipped", workflow.Succeeded)
	mustState(t, engine, "afterC", workflow.Omitted)
	mustState(t, engine, "joinConditionalOmitted", workflow.Omitted)
	mustState(t, engine, "joinToleratesOmitted", workflow.Succeeded)
}

func TestEmptyWithParamSkipsGroupAndUnlocksFanIn(t *testing.T) {
	spec := &workflow.Workflow{
		Name:        "empty-fanout",
		Parallelism: 1,
		Nodes: []workflow.Node{
			{Name: "source"},
			{Name: "fan", Dependencies: []string{"source"}, WithParam: "source.outputs.items"},
			{
				Name:                 "merge",
				Dependencies:         []string{"fan"},
				DependencyExpression: "fan.Succeeded || fan.Skipped",
			},
			{Name: "after", Dependencies: []string{"merge"}},
		},
	}
	executor := workflow.ExecutorFunc(func(_ context.Context, task workflow.Task) (interface{}, error) {
		if task.NodeName == "source" {
			return map[string]interface{}{"items": []interface{}{}}, nil
		}
		return task.NodeName + "-ok", nil
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		t.Fatalf("empty fan-out should not fail or hang: %v", err)
	}
	mustState(t, engine, "source", workflow.Succeeded)
	mustState(t, engine, "fan", workflow.Skipped)
	mustState(t, engine, "merge", workflow.Succeeded)
	mustState(t, engine, "after", workflow.Succeeded)
	if result, _ := engine.Result("fan"); len(result.FanOut) != 0 {
		t.Fatalf("empty fan-out has %d children, want 0", len(result.FanOut))
	}
}

func TestWithParamReadsArgoStylePathFromFlatOutput(t *testing.T) {
	spec := &workflow.Workflow{
		Name:        "argo-path",
		Parallelism: 2,
		Nodes: []workflow.Node{
			{Name: "source"},
			{
				Name:         "fan",
				Dependencies: []string{"source"},
				WithParam:    "{{tasks.source.outputs.parameters.items}}",
			},
		},
	}
	var mu sync.Mutex
	visited := make([]int, 0, 2)
	executor := workflow.ExecutorFunc(func(_ context.Context, task workflow.Task) (interface{}, error) {
		if task.NodeName == "source" {
			return map[string]interface{}{"items": []interface{}{"x", "y"}}, nil
		}
		mu.Lock()
		visited = append(visited, task.ItemIndex)
		mu.Unlock()
		return task.Item, nil
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		t.Fatal(err)
	}
	result, _ := engine.Result("fan")
	if result.State != workflow.Succeeded || len(result.FanOut) != 2 {
		t.Fatalf("fan result = %+v", result)
	}
	mu.Lock()
	defer mu.Unlock()
	if len(visited) != 2 {
		t.Fatalf("fan-out executed %d children, want 2", len(visited))
	}
}

func TestRetryBackoffAndContinueOn(t *testing.T) {
	var mu sync.Mutex
	flakyAttempts := 0
	continueAttempts := 0
	spec := &workflow.Workflow{
		Name:        "retry-continue",
		Parallelism: 2,
		Nodes: []workflow.Node{
			{
				Name: "flaky",
				Retry: &workflow.RetryPolicy{
					MaxAttempts: 3,
					Backoff:     time.Millisecond,
					Factor:      2,
				},
			},
			{Name: "afterFlaky", Dependencies: []string{"flaky"}},
			{
				Name:       "tolerated",
				ContinueOn: &workflow.ContinueOn{Failed: true},
			},
			{Name: "afterTolerated", Dependencies: []string{"tolerated"}},
		},
	}
	executor := workflow.ExecutorFunc(func(_ context.Context, task workflow.Task) (interface{}, error) {
		switch task.NodeName {
		case "flaky":
			mu.Lock()
			flakyAttempts++
			attempt := flakyAttempts
			mu.Unlock()
			if attempt < 3 {
				return nil, fmt.Errorf("transient attempt %d", attempt)
			}
			return "flaky-ok", nil
		case "tolerated":
			mu.Lock()
			continueAttempts++
			mu.Unlock()
			return nil, errors.New("tolerated failure")
		default:
			return task.NodeName + "-ok", nil
		}
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		t.Fatalf("retry/continueOn workflow should succeed: %v", err)
	}
	mustState(t, engine, "flaky", workflow.Succeeded)
	mustState(t, engine, "afterFlaky", workflow.Succeeded)
	mustState(t, engine, "tolerated", workflow.Succeeded)
	mustState(t, engine, "afterTolerated", workflow.Succeeded)
	flakyResult, _ := engine.Result("flaky")
	if flakyResult.Attempts != 3 {
		t.Fatalf("flaky attempts = %d, want 3", flakyResult.Attempts)
	}
	toleratedResult, _ := engine.Result("tolerated")
	if !toleratedResult.ToleratedFailure || toleratedResult.Error == "" {
		t.Fatalf("tolerated failure was not retained in result: %+v", toleratedResult)
	}
	mu.Lock()
	defer mu.Unlock()
	if flakyAttempts != 3 || continueAttempts != 1 {
		t.Fatalf("attempt counters = flaky:%d continue:%d", flakyAttempts, continueAttempts)
	}
}

func TestParallelismLimitIsEnforced(t *testing.T) {
	nodes := make([]workflow.Node, 9)
	for i := range nodes {
		nodes[i] = workflow.Node{Name: fmt.Sprintf("n%d", i)}
	}
	spec := &workflow.Workflow{Name: "parallel-limit", Parallelism: 3, Nodes: nodes}
	var current int32
	var maxSeen int32
	executor := workflow.ExecutorFunc(func(_ context.Context, task workflow.Task) (interface{}, error) {
		running := atomic.AddInt32(&current, 1)
		for {
			old := atomic.LoadInt32(&maxSeen)
			if running <= old || atomic.CompareAndSwapInt32(&maxSeen, old, running) {
				break
			}
		}
		time.Sleep(3 * time.Millisecond)
		atomic.AddInt32(&current, -1)
		return task.NodeName, nil
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		t.Fatal(err)
	}
	if maxSeen > 3 {
		t.Fatalf("observed %d concurrent tasks, parallelism is 3", maxSeen)
	}
	if maxSeen < 2 {
		t.Fatalf("parallel execution was not used, max concurrency = %d", maxSeen)
	}
	for _, node := range nodes {
		mustState(t, engine, node.Name, workflow.Succeeded)
	}
}

func TestNodeLocalParameterIsVisibleToWhen(t *testing.T) {
	spec := &workflow.Workflow{Nodes: []workflow.Node{
		{
			Name:       "A",
			When:       "{{params.local}}",
			Parameters: map[string]string{"local": "true"},
		},
	}}
	called := false
	engine, err := workflow.New(spec, workflow.ExecutorFunc(func(_ context.Context, _ workflow.Task) (interface{}, error) {
		called = true
		return nil, nil
	}))
	if err != nil {
		t.Fatal(err)
	}
	if err := engine.Run(context.Background()); err != nil {
		t.Fatal(err)
	}
	if !called {
		t.Fatal("node-local parameter was not visible to when expression")
	}
	mustState(t, engine, "A", workflow.Succeeded)
}

func TestFailFastCancelsInFlightAndIgnoresPending(t *testing.T) {
	bStarted := make(chan struct{})
	bCanceled := make(chan struct{})
	spec := &workflow.Workflow{
		Name:        "fail-fast",
		FailFast:    true,
		Parallelism: 2,
		Nodes: []workflow.Node{
			{Name: "A"},
			{Name: "B"},
			{Name: "C", Dependencies: []string{"A"}},
		},
	}
	var once sync.Once
	executor := workflow.ExecutorFunc(func(ctx context.Context, task workflow.Task) (interface{}, error) {
		switch task.NodeName {
		case "A":
			waitFor(t, bStarted, "B to start")
			return nil, errors.New("A failed")
		case "B":
			once.Do(func() { close(bStarted) })
			<-ctx.Done()
			close(bCanceled)
			return nil, ctx.Err()
		case "C":
			t.Errorf("C must not be dispatched after failFast")
		}
		return nil, nil
	})
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() { done <- engine.Run(context.Background()) }()
	runErr := waitForRun(t, done, "fail-fast run")
	var executionErr *workflow.ExecutionError
	if !errors.As(runErr, &executionErr) || !executionErr.Aborted {
		t.Fatalf("Run error = %v, want aborted ExecutionError", runErr)
	}
	waitFor(t, bCanceled, "in-flight cancellation")
	mustState(t, engine, "A", workflow.Failed)
	mustState(t, engine, "B", workflow.Omitted)
	mustState(t, engine, "C", workflow.Omitted)

	// A terminal fail-fast checkpoint must restore to the identical terminal
	// state without dispatching any more work.
	data, err := engine.MarshalSnapshot()
	if err != nil {
		t.Fatal(err)
	}
	restored, err := workflow.ResumeBytes(spec, executor, data)
	if err != nil {
		t.Fatal(err)
	}
	restoredErr := restored.Run(context.Background())
	if !errors.As(restoredErr, &executionErr) || !executionErr.Aborted {
		t.Fatalf("restored terminal error = %v", restoredErr)
	}
	mustState(t, restored, "A", workflow.Failed)
	mustState(t, restored, "B", workflow.Omitted)
	mustState(t, restored, "C", workflow.Omitted)
}

type interruptionExecutor struct {
	mu sync.Mutex

	counts map[string]int

	item0Done    chan struct{}
	item1Started chan struct{}
	item2Started chan struct{}
	mergeStarted chan struct{}
}

func newInterruptionExecutor() *interruptionExecutor {
	return &interruptionExecutor{
		counts:       make(map[string]int),
		item0Done:    make(chan struct{}),
		item1Started: make(chan struct{}),
		item2Started: make(chan struct{}),
		mergeStarted: make(chan struct{}),
	}
}

func (x *interruptionExecutor) count(key string) int {
	x.mu.Lock()
	defer x.mu.Unlock()
	return x.counts[key]
}

func (x *interruptionExecutor) increment(key string) int {
	x.mu.Lock()
	defer x.mu.Unlock()
	x.counts[key]++
	return x.counts[key]
}

func (x *interruptionExecutor) Execute(ctx context.Context, task workflow.Task) (interface{}, error) {
	switch task.NodeName {
	case "source":
		x.increment("source")
		return map[string]interface{}{"items": []interface{}{"a", "b", "c"}}, nil
	case "items":
		key := fmt.Sprintf("item%d", task.ItemIndex)
		attempt := x.increment(key)
		if attempt == 1 {
			switch task.ItemIndex {
			case 0:
				close(x.item0Done)
				return "item-0", nil
			case 1:
				close(x.item1Started)
			case 2:
				close(x.item2Started)
			}
			<-ctx.Done()
			return nil, ctx.Err()
		}
		return fmt.Sprintf("item-%d", task.ItemIndex), nil
	case "merge":
		attempt := x.increment("merge")
		if attempt == 1 {
			close(x.mergeStarted)
			<-ctx.Done()
			return nil, ctx.Err()
		}
		return "merged", nil
	default:
		return nil, fmt.Errorf("unexpected node %s", task.NodeName)
	}
}

func TestMultiRoundCheckpointResumeIsIdempotent(t *testing.T) {
	spec := &workflow.Workflow{
		Name:        "resume",
		Parallelism: 2,
		Nodes: []workflow.Node{
			{Name: "source"},
			{Name: "items", Dependencies: []string{"source"}, WithParam: "source.outputs.items"},
			{
				Name:                 "merge",
				Dependencies:         []string{"items"},
				DependencyExpression: "items.Succeeded || items.Skipped",
			},
		},
	}
	executor := newInterruptionExecutor()
	engine, err := workflow.New(spec, executor)
	if err != nil {
		t.Fatal(err)
	}

	ctx1, cancel1 := context.WithCancel(context.Background())
	done1 := make(chan error, 1)
	go func() { done1 <- engine.Run(ctx1) }()

	waitFor(t, executor.item0Done, "first fan-out item")
	waitFor(t, executor.item1Started, "running fan-out item 1")
	waitFor(t, executor.item2Started, "running fan-out item 2")
	if engine.State("source") != workflow.Succeeded {
		t.Fatalf("source state = %s, want Succeeded", engine.State("source"))
	}
	snapshot1 := engine.Snapshot()
	cancel1()
	if err := waitForRun(t, done1, "first interrupted run"); !errors.Is(err, context.Canceled) {
		t.Fatalf("first run error = %v, want context.Canceled", err)
	}

	data, err := json.Marshal(snapshot1)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := workflow.UnmarshalSnapshot(data)
	if err != nil {
		t.Fatal(err)
	}
	resumed1, err := workflow.Resume(spec, executor, decoded)
	if err != nil {
		t.Fatal(err)
	}
	ctx2, cancel2 := context.WithCancel(context.Background())
	done2 := make(chan error, 1)
	go func() { done2 <- resumed1.Run(ctx2) }()
	waitFor(t, executor.mergeStarted, "merge after resumed fan-out")

	if got := executor.count("source"); got != 1 {
		t.Fatalf("source executed %d times, want 1", got)
	}
	if got := executor.count("item0"); got != 1 {
		t.Fatalf("already succeeded item0 executed %d times, want 1", got)
	}
	if got := executor.count("item1"); got != 2 {
		t.Fatalf("interrupted item1 executed %d times, want 2", got)
	}
	if got := executor.count("item2"); got != 2 {
		t.Fatalf("interrupted item2 executed %d times, want 2", got)
	}
	if resumed1.State("items") != workflow.Succeeded {
		t.Fatalf("fan-out state = %s, want Succeeded", resumed1.State("items"))
	}
	snapshot2 := resumed1.Snapshot()
	cancel2()
	if err := waitForRun(t, done2, "second interrupted run"); !errors.Is(err, context.Canceled) {
		t.Fatalf("second run error = %v, want context.Canceled", err)
	}

	decoded2, err := workflow.UnmarshalSnapshot(mustMarshal(t, snapshot2))
	if err != nil {
		t.Fatal(err)
	}
	resumed2, err := workflow.Resume(spec, executor, decoded2)
	if err != nil {
		t.Fatal(err)
	}
	if err := resumed2.Run(context.Background()); err != nil {
		t.Fatalf("final resumed run failed: %v", err)
	}
	mustState(t, resumed2, "source", workflow.Succeeded)
	mustState(t, resumed2, "items", workflow.Succeeded)
	mustState(t, resumed2, "merge", workflow.Succeeded)
	if got := executor.count("source"); got != 1 {
		t.Fatalf("source executed %d times after final resume, want 1", got)
	}
	if got := executor.count("item0"); got != 1 {
		t.Fatalf("item0 executed %d times after final resume, want 1", got)
	}
	if got := executor.count("merge"); got != 2 {
		t.Fatalf("merge executed %d times, want 2 (interrupted once)", got)
	}
}

func mustMarshal(t *testing.T, value interface{}) []byte {
	t.Helper()
	data, err := json.Marshal(value)
	if err != nil {
		t.Fatal(err)
	}
	return data
}
