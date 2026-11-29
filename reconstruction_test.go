package ownership

import (
	"errors"
	"reflect"
	"testing"
)

type lineageChain struct {
	e      *Engine
	source ObjectID
	mid    ObjectID
	leaf   ObjectID
}

func buildLineageChain(t *testing.T, tweakLeaf func(*TaskSpec)) lineageChain {
	t.Helper()
	e := mustEngine(t)
	mustObject(t, e, nodeA, "S", 10, nodeA)

	mustSubmit(t, e, taskSpec("T1", nodeA, []ObjectID{"S"}, []ObjectID{"A1"}))
	mustFinish(t, e, "T1", nodeA)
	mustSubmit(t, e, taskSpec("T2", nodeA, []ObjectID{"A1"}, []ObjectID{"B1"}))
	mustFinish(t, e, "T2", nodeB)
	leafSpec := taskSpec("T3", nodeA, []ObjectID{"B1"}, []ObjectID{"C1"})
	if tweakLeaf != nil {
		tweakLeaf(&leafSpec)
	}
	mustSubmit(t, e, leafSpec)
	mustFinish(t, e, "T3", nodeC)
	return lineageChain{e: e, source: "S", mid: "A1", leaf: "C1"}
}

func TestReconstructionSkipsLiveIntermediate(t *testing.T) {
	chain := buildLineageChain(t, nil)
	e := chain.e

	report, err := e.FailNode(nodeC)
	if err != nil {
		t.Fatalf("FailNode C: %v", err)
	}
	if !reflect.DeepEqual(report.LostObjects, []ObjectID{"C1"}) {
		t.Fatalf("lost = %v, want [C1]", report.LostObjects)
	}
	plan := report.Plans["C1"]
	if plan == nil {
		t.Fatalf("no plan for C1: %v", report.PlanErrors["C1"])
	}
	if got, want := taskIDs(plan), []TaskID{"T3"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("plan tasks = %v, want %v", got, want)
	}
	if !reflect.DeepEqual(plan.Skipped, []ObjectID{"B1"}) {
		t.Fatalf("skipped = %v, want [B1]", plan.Skipped)
	}

	result, err := e.ExecutePlan(plan, nodeD)
	if err != nil {
		t.Fatalf("ExecutePlan: %v", err)
	}
	if got, want := scheduledIDs(result), []TaskID{"T3"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("scheduled = %v, want %v", got, want)
	}
	if !reflect.DeepEqual(e.Locations("C1"), []NodeID{nodeD}) {
		t.Fatalf("C1 locations = %v, want [node-d]", e.Locations("C1"))
	}
	if !reflect.DeepEqual(e.Locations("B1"), []NodeID{nodeB}) {
		t.Fatalf("live intermediate B1 was moved: %v", e.Locations("B1"))
	}
	if !reflect.DeepEqual(e.Locations("A1"), []NodeID{nodeA}) {
		t.Fatalf("live intermediate A1 was moved: %v", e.Locations("A1"))
	}
	if ti, _ := e.Task("T3"); ti.Retries != 1 {
		t.Fatalf("T3 retries = %d, want 1", ti.Retries)
	}
	if ti, _ := e.Task("T2"); ti.Retries != 0 {
		t.Fatalf("T2 should not have been replayed, retries=%d", ti.Retries)
	}
}

func TestReconstructionMinimalMissingSubgraphInTopologicalOrder(t *testing.T) {
	chain := buildLineageChain(t, nil)
	e := chain.e

	if _, err := e.FailNode(nodeB); err != nil {
		t.Fatalf("FailNode B: %v", err)
	}
	report, err := e.FailNode(nodeC)
	if err != nil {
		t.Fatalf("FailNode C: %v", err)
	}
	plan := report.Plans["C1"]
	if plan == nil {
		t.Fatalf("no plan for C1: %v", report.PlanErrors["C1"])
	}
	if got, want := taskIDs(plan), []TaskID{"T2", "T3"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("plan tasks = %v, want %v", got, want)
	}
	for _, id := range taskIDs(plan) {
		if id == "T1" {
			t.Fatal("plan must not replay the producer of still-live A1")
		}
	}
	if !reflect.DeepEqual(plan.Skipped, []ObjectID{"A1"}) {
		t.Fatalf("skipped = %v, want [A1]", plan.Skipped)
	}

	result, err := e.ExecutePlan(plan, nodeD)
	if err != nil {
		t.Fatalf("ExecutePlan: %v", err)
	}
	if got, want := scheduledIDs(result), []TaskID{"T2", "T3"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("schedule order = %v, want %v", got, want)
	}
	if !reflect.DeepEqual(e.Locations("B1"), []NodeID{nodeD}) {
		t.Fatalf("B1 locations = %v, want [node-d]", e.Locations("B1"))
	}
	if !reflect.DeepEqual(e.Locations("C1"), []NodeID{nodeD}) {
		t.Fatalf("C1 locations = %v, want [node-d]", e.Locations("C1"))
	}
	if !reflect.DeepEqual(e.Locations("A1"), []NodeID{nodeA}) {
		t.Fatalf("A1 should have been skipped, locations=%v", e.Locations("A1"))
	}
}

func TestReconstructionRetryLimit(t *testing.T) {
	chain := buildLineageChain(t, func(spec *TaskSpec) { spec.MaxRetries = 1 })
	e := chain.e

	if err := e.LoseReplicas("C1"); err != nil {
		t.Fatalf("LoseReplicas: %v", err)
	}
	if _, err := e.Reconstruct("C1", nodeD); err != nil {
		t.Fatalf("first Reconstruct: %v", err)
	}
	if ti, _ := e.Task("T3"); ti.Retries != 1 {
		t.Fatalf("T3 retries = %d, want 1", ti.Retries)
	}

	if err := e.LoseReplicas("C1"); err != nil {
		t.Fatalf("LoseReplicas 2: %v", err)
	}
	_, err := e.PlanReconstruction("C1")
	var lostErr *ObjectLostError
	if !errors.As(err, &lostErr) || lostErr.Cause != LossRetryExhausted {
		t.Fatalf("second plan err = %v, want retry-exhausted ObjectLostError", err)
	}
	var retryErr *RetryLimitError
	if !errors.As(err, &retryErr) || retryErr.Used != 1 || retryErr.MaxRetries != 1 {
		t.Fatalf("retry detail = %+v, want used=1 max=1", retryErr)
	}
	if info, _ := e.ObjectInfo("C1"); info.Recomputable {
		t.Fatal("C1 should be non-recomputable after retry exhaustion")
	}
}

func TestNonDeterministicTaskBlocksReconstruction(t *testing.T) {
	chain := buildLineageChain(t, func(spec *TaskSpec) { spec.Deterministic = false })
	e := chain.e
	if err := e.LoseReplicas("C1"); err != nil {
		t.Fatalf("LoseReplicas: %v", err)
	}
	_, err := e.PlanReconstruction("C1")
	var lostErr *ObjectLostError
	if !errors.As(err, &lostErr) || lostErr.Cause != LossNonDeterministic {
		t.Fatalf("plan err = %v, want non-deterministic ObjectLostError", err)
	}
	if info, _ := e.ObjectInfo("C1"); info.Recomputable {
		t.Fatal("non-deterministic output must not be recomputable")
	}
}

func TestReconstructionFailurePropagatesToWaitingTask(t *testing.T) {
	chain := buildLineageChain(t, func(spec *TaskSpec) {
		spec.Deterministic = false
	})
	e := chain.e
	// A task waiting on C1 makes the failure observable to a downstream waiter.
	mustSubmit(t, e, taskSpec("wait", nodeD, []ObjectID{"C1"}, []ObjectID{"D1"}))

	report, err := e.FailNode(nodeC)
	if err != nil {
		t.Fatalf("FailNode C: %v", err)
	}
	if report.Plans["C1"] != nil {
		t.Fatal("C1 should not have a valid plan")
	}
	planErr := report.PlanErrors["C1"]
	var lostErr *ObjectLostError
	if !errors.As(planErr, &lostErr) || lostErr.Cause != LossNonDeterministic {
		t.Fatalf("plan error = %v, want non-deterministic loss", planErr)
	}
	ti, _ := e.Task("wait")
	if ti.State != TaskFailed || !errors.As(ti.Err, &lostErr) || lostErr.Cause != LossNonDeterministic {
		t.Fatalf("waiting task = %+v, want ObjectLostError(non_deterministic)", ti)
	}
}

func taskIDs(plan *ReconstructionPlan) []TaskID {
	out := make([]TaskID, 0, len(plan.Tasks))
	for _, task := range plan.Tasks {
		out = append(out, task.TaskID)
	}
	return out
}

func scheduledIDs(result *ExecutionResult) []TaskID {
	out := make([]TaskID, 0, len(result.Scheduled))
	for _, task := range result.Scheduled {
		out = append(out, task.TaskID)
	}
	return out
}
