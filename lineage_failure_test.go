package ownership

import (
	"errors"
	"reflect"
	"testing"
)

func TestLineageBudgetFIFOTrimCascadeAndLostError(t *testing.T) {
	e := mustEngine(t, WithLineageBudget(100))
	mustObject(t, e, nodeA, "S1", 10, nodeA)
	mustObject(t, e, nodeA, "S2", 10, nodeA)

	t1 := taskSpec("T1", nodeA, []ObjectID{"S1"}, []ObjectID{"A"})
	t1.LineageBytes = 60
	mustSubmit(t, e, t1)
	mustFinish(t, e, "T1", nodeB) // A's only replica is on nodeB

	t2 := taskSpec("T2", nodeA, []ObjectID{"S2"}, []ObjectID{"B"})
	t2.LineageBytes = 60
	mustSubmit(t, e, t2) // FIFO evicts T1

	if got := e.LineageUsage(); got != 60 {
		t.Fatalf("lineage usage = %d, want 60", got)
	}
	aInfo, _ := e.ObjectInfo("A")
	if !aInfo.LineageTrimmed || aInfo.Recomputable {
		t.Fatalf("A should be trimmed and non-recomputable: %+v", aInfo)
	}
	if e.IsAlive("S1") {
		t.Fatal("S1 should be collected when T1's lineage is evicted")
	}
	bInfo, _ := e.ObjectInfo("B")
	if bInfo.LineageTrimmed || !bInfo.Recomputable {
		t.Fatalf("B should retain lineage: %+v", bInfo)
	}
	if ti, _ := e.Task("T1"); ti.LineageRetained {
		t.Fatal("T1 lineage should be gone")
	}

	// Add a waiting task with a small lineage entry. It fits alongside T2 and
	// takes a lineage ref on A.
	t4 := taskSpec("T4", nodeA, []ObjectID{"A"}, []ObjectID{"W"})
	t4.LineageBytes = 35
	mustSubmit(t, e, t4)
	if got := e.LineageUsage(); got != 95 {
		t.Fatalf("lineage usage = %d, want 95", got)
	}

	report, err := e.FailNode(nodeB)
	if err != nil {
		t.Fatalf("FailNode: %v", err)
	}
	if !reflect.DeepEqual(report.LostObjects, []ObjectID{"A"}) {
		t.Fatalf("lost objects = %v, want [A]", report.LostObjects)
	}
	planErr := report.PlanErrors["A"]
	var lostErr *ObjectLostError
	if !errors.As(planErr, &lostErr) || lostErr.Cause != LossLineageTrimmed {
		t.Fatalf("plan error = %v, want ObjectLostError(lineage_trimmed)", planErr)
	}
	var budgetErr *LineageBudgetError
	if !errors.As(planErr, &budgetErr) || budgetErr.Required != 60 || budgetErr.Budget != 100 {
		t.Fatalf("plan error budget detail = %+v, want required=60 budget=100", budgetErr)
	}
	task, _ := e.Task("T4")
	if task.State != TaskFailed {
		t.Fatalf("T4 state = %s, want failed", task.State)
	}
	if !errors.As(task.Err, &lostErr) || lostErr.Cause != LossLineageTrimmed {
		t.Fatalf("T4 err = %v, want lineage-trimmed ObjectLostError", task.Err)
	}
	aInfo, _ = e.ObjectInfo("A")
	if !aInfo.LineageTrimmed || !errors.As(aInfo.LineageError, &budgetErr) {
		t.Fatal("A must remain marked non-recomputable with a budget error")
	}
}

func TestPinnedLineageIsNotFIFOEvicted(t *testing.T) {
	e := mustEngine(t, WithLineageBudget(100))
	t1 := taskSpec("T1", nodeA, nil, []ObjectID{"A"})
	t1.LineageBytes = 60
	mustSubmit(t, e, t1)
	if err := e.PinLineage("A"); err != nil {
		t.Fatalf("PinLineage: %v", err)
	}

	t2 := taskSpec("T2", nodeA, nil, []ObjectID{"B"})
	t2.LineageBytes = 60
	mustSubmit(t, e, t2) // pinned T1 survives; the new T2 is the only evictable entry

	if aInfo, _ := e.ObjectInfo("A"); aInfo.LineageTrimmed {
		t.Fatal("pinned A lineage was evicted")
	}
	if bInfo, _ := e.ObjectInfo("B"); !bInfo.LineageTrimmed {
		t.Fatal("B lineage should be evicted when the budget is full of pinned lineage")
	}
	if ti, _ := e.Task("T1"); !ti.LineageRetained {
		t.Fatal("T1 should retain pinned lineage")
	}
	if got := e.LineageUsage(); got != 60 {
		t.Fatalf("lineage usage = %d, want 60", got)
	}

	if err := e.UnpinLineage("A"); err != nil {
		t.Fatalf("UnpinLineage: %v", err)
	}
	t3 := taskSpec("T3", nodeA, nil, []ObjectID{"C"})
	t3.LineageBytes = 60
	mustSubmit(t, e, t3) // now unpinned T1 is the oldest evictable
	if aInfo, _ := e.ObjectInfo("A"); !aInfo.LineageTrimmed {
		t.Fatal("unpinned A should now be evicted")
	}
	if cInfo, _ := e.ObjectInfo("C"); cInfo.LineageTrimmed {
		t.Fatal("newest C lineage should survive")
	}
}

func TestSetLineageBudgetEvictsOldestEntry(t *testing.T) {
	e := mustEngine(t, WithLineageBudget(200))
	t1 := taskSpec("T1", nodeA, nil, []ObjectID{"A"})
	t1.LineageBytes = 60
	mustSubmit(t, e, t1)
	t2 := taskSpec("T2", nodeA, nil, []ObjectID{"B"})
	t2.LineageBytes = 60
	mustSubmit(t, e, t2)
	if got := e.LineageUsage(); got != 120 {
		t.Fatalf("usage = %d, want 120", got)
	}

	e.SetLineageBudget(60)
	if got := e.LineageUsage(); got != 60 {
		t.Fatalf("usage after shrink = %d, want 60", got)
	}
	if info, _ := e.ObjectInfo("A"); !info.LineageTrimmed {
		t.Fatal("oldest A lineage should be evicted after budget shrink")
	}
	if info, _ := e.ObjectInfo("B"); info.LineageTrimmed {
		t.Fatal("newer B lineage should remain")
	}
}

func TestForwardedBorrowSurvivesOriginalBorrowerFailure(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)

	token, err := e.Borrow("X", nodeB)
	if err != nil {
		t.Fatalf("Borrow: %v", err)
	}
	if err := e.ForwardBorrow(token, nodeC); err != nil {
		t.Fatalf("ForwardBorrow: %v", err)
	}
	if _, err := e.FailNode(nodeB); err != nil {
		t.Fatalf("FailNode B: %v", err)
	}
	wantRefs(t, e, "X", RefCounts{Borrowed: 1})
	if !e.IsAlive("X") {
		t.Fatal("forwarded borrow should survive the original borrower's failure")
	}
	if err := e.ReturnBorrow(token); err != nil {
		t.Fatalf("ReturnBorrow: %v", err)
	}
	if e.IsAlive("X") {
		t.Fatal("X should be collected after the forwarded borrow returns")
	}
}

func TestBorrowerNodeFailureReleasesBorrowRef(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	if _, err := e.Borrow("X", nodeB); err != nil {
		t.Fatalf("Borrow: %v", err)
	}
	if _, err := e.FailNode(nodeB); err != nil {
		t.Fatalf("FailNode B: %v", err)
	}
	if e.IsAlive("X") {
		t.Fatal("borrow held by failed node should be released, allowing X GC")
	}
}

func TestLocalRefHolderFailureReleasesRef(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	ref, err := e.AcquireLocal("X", nodeB)
	if err != nil {
		t.Fatalf("AcquireLocal: %v", err)
	}
	if _, err := e.FailNode(nodeB); err != nil {
		t.Fatalf("FailNode B: %v", err)
	}
	if ref.active {
		t.Fatal("local ref held by failed node should be marked inactive")
	}
	if e.IsAlive("X") {
		t.Fatal("X should be collected after the failed node's local ref is released")
	}
	if err := e.ReleaseLocal(ref); !errors.Is(err, ErrDoubleRelease) {
		t.Fatalf("ReleaseLocal after node failure = %v, want ErrDoubleRelease", err)
	}
}

func TestFailTaskPropagatesToDependents(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	mustSubmit(t, e, taskSpec("T1", nodeA, []ObjectID{"X"}, []ObjectID{"Y"}))
	mustSubmit(t, e, taskSpec("T2", nodeA, []ObjectID{"Y"}, []ObjectID{"Z"}))

	cause := errors.New("boom")
	if err := e.FailTask("T1", cause); err != nil {
		t.Fatalf("FailTask: %v", err)
	}
	t1, _ := e.Task("T1")
	t2, _ := e.Task("T2")
	if t1.State != TaskFailed || !errors.Is(t1.Err, cause) {
		t.Fatalf("T1 = %+v, want failed with cause", t1)
	}
	if t2.State != TaskFailed || !errors.Is(t2.Err, cause) {
		t.Fatalf("T2 = %+v, want propagated cause", t2)
	}
	if info, _ := e.ObjectInfo("Y"); info.PendingError == nil {
		t.Fatal("failed task output Y should carry the failure")
	}
}

func TestOwnerDiedPropagatesThroughDependentTasks(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)

	mustSubmit(t, e, taskSpec("T1", nodeB, []ObjectID{"X"}, []ObjectID{"Y"}))
	mustSubmit(t, e, taskSpec("T2", nodeC, []ObjectID{"Y"}, []ObjectID{"Z"}))

	mustSubmit(t, e, taskSpec("Tf", nodeD, []ObjectID{"X"}, []ObjectID{"W"}))
	mustFinish(t, e, "Tf", nodeD)
	mustSubmit(t, e, taskSpec("T4", nodeD, []ObjectID{"W"}, []ObjectID{"V"}))

	report, err := e.FailNode(nodeA)
	if err != nil {
		t.Fatalf("FailNode: %v", err)
	}
	if !reflect.DeepEqual(report.OwnerLostObjects, []ObjectID{"X"}) {
		t.Fatalf("owner lost objects = %v, want [X]", report.OwnerLostObjects)
	}

	for _, id := range []TaskID{"T1", "T2"} {
		ti, _ := e.Task(id)
		var ownerErr *OwnerDiedError
		if ti.State != TaskFailed || !errors.As(ti.Err, &ownerErr) {
			t.Fatalf("%s = %+v, want failed with OwnerDiedError", id, ti)
		}
	}
	if ti, _ := e.Task("Tf"); ti.State != TaskFinished || ti.Err != nil {
		t.Fatalf("finished task Tf should not be failed: %+v", ti)
	}
	if ti, _ := e.Task("T4"); ti.State != TaskSubmitted || ti.Err != nil {
		t.Fatalf("T4 depends only on live W and should still wait: %+v", ti)
	}
	info, _ := e.ObjectInfo("X")
	if !info.OwnerDied || !info.Lost {
		t.Fatalf("X status = %+v, want owner-died and lost", info)
	}
	var ownerErr *OwnerDiedError
	if !errors.As(info.PendingError, &ownerErr) {
		t.Fatalf("X pending error = %v, want OwnerDiedError", info.PendingError)
	}
}

func TestTaskOwnerDeathFailsItsDownstream(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)

	mustSubmit(t, e, taskSpec("T1", nodeB, []ObjectID{"X"}, []ObjectID{"Y"}))
	mustSubmit(t, e, taskSpec("T2", nodeC, []ObjectID{"Y"}, []ObjectID{"Z"}))
	if _, err := e.FailNode(nodeB); err != nil {
		t.Fatalf("FailNode B: %v", err)
	}
	for _, id := range []TaskID{"T1", "T2"} {
		ti, _ := e.Task(id)
		var ownerErr *OwnerDiedError
		if ti.State != TaskFailed || !errors.As(ti.Err, &ownerErr) {
			t.Fatalf("%s = %+v, want OwnerDiedError", id, ti)
		}
	}
}
