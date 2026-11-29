package ownership

import (
	"errors"
	"reflect"
	"testing"
)

const (
	nodeA NodeID = "node-a"
	nodeB NodeID = "node-b"
	nodeC NodeID = "node-c"
	nodeD NodeID = "node-d"
)

func mustEngine(t *testing.T, opts ...Option) *Engine {
	t.Helper()
	e := NewEngine(opts...)
	for _, id := range []NodeID{nodeA, nodeB, nodeC, nodeD} {
		if err := e.AddNode(id, 0); err != nil {
			t.Fatalf("AddNode(%s): %v", id, err)
		}
	}
	return e
}

func mustObject(t *testing.T, e *Engine, owner NodeID, id ObjectID, size int64, replicas ...NodeID) {
	t.Helper()
	if err := e.CreateObjectWithID(owner, id, size); err != nil {
		t.Fatalf("CreateObjectWithID(%s): %v", id, err)
	}
	for _, node := range replicas {
		if err := e.PutReplica(id, node); err != nil {
			t.Fatalf("PutReplica(%s, %s): %v", id, node, err)
		}
	}
}

func mustSubmit(t *testing.T, e *Engine, spec TaskSpec) TaskInfo {
	t.Helper()
	info, err := e.SubmitTask(spec)
	if err != nil {
		t.Fatalf("SubmitTask(%s): %v", spec.ID, err)
	}
	return info
}

func mustFinish(t *testing.T, e *Engine, task TaskID, node NodeID) {
	t.Helper()
	if err := e.FinishTask(task, node); err != nil {
		t.Fatalf("FinishTask(%s): %v", task, err)
	}
}

func mustRefs(t *testing.T, e *Engine, id ObjectID) RefCounts {
	t.Helper()
	refs, ok := e.RefCounts(id)
	if !ok {
		t.Fatalf("RefCounts(%s): object missing", id)
	}
	return refs
}

func wantRefs(t *testing.T, e *Engine, id ObjectID, want RefCounts) {
	t.Helper()
	got := mustRefs(t, e, id)
	if got != want {
		t.Fatalf("refs(%s) = %+v, want %+v", id, got, want)
	}
}

func taskSpec(id TaskID, owner NodeID, inputs, outputs []ObjectID) TaskSpec {
	return TaskSpec{
		ID:            id,
		Owner:         owner,
		Inputs:        inputs,
		Outputs:       outputs,
		Deterministic: true,
		MaxRetries:    3,
	}
}

func TestFiveRefKindsAndZeroRefGC(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	mustObject(t, e, nodeC, "Y", 10)

	// X starts with a submitted ref and lineage ref from task T.
	mustSubmit(t, e, TaskSpec{
		ID:            "T",
		Owner:         nodeA,
		Inputs:        []ObjectID{"X"},
		Outputs:       []ObjectID{"Z"},
		Deterministic: true,
		MaxRetries:    3,
	})
	wantRefs(t, e, "X", RefCounts{Submitted: 1, Lineage: 1})

	local, err := e.AcquireLocal("X", nodeA)
	if err != nil {
		t.Fatalf("AcquireLocal: %v", err)
	}
	xBorrow, err := e.Borrow("X", nodeB)
	if err != nil {
		t.Fatalf("Borrow B: %v", err)
	}
	xCarrierBorrow, err := e.Borrow("X", nodeC)
	if err != nil {
		t.Fatalf("Borrow C: %v", err)
	}
	if err := e.NestBorrow(xCarrierBorrow, "Y"); err != nil {
		t.Fatalf("NestBorrow: %v", err)
	}
	if err := e.ReturnBorrow(xCarrierBorrow); !errors.Is(err, ErrNestedBorrow) {
		t.Fatalf("ReturnBorrow(nested) err = %v, want ErrNestedBorrow", err)
	}
	wantRefs(t, e, "X", RefCounts{
		Local:     1,
		Submitted: 1,
		Borrowed:  1,
		Nested:    1,
		Lineage:   1,
	})

	if err := e.ReleaseLocal(local); err != nil {
		t.Fatalf("ReleaseLocal: %v", err)
	}
	wantRefs(t, e, "X", RefCounts{Submitted: 1, Borrowed: 1, Nested: 1, Lineage: 1})
	if !e.IsAlive("X") {
		t.Fatal("X collected while borrowed/nested/submitted/lineage refs remain")
	}

	mustFinish(t, e, "T", nodeA)
	wantRefs(t, e, "X", RefCounts{Borrowed: 1, Nested: 1, Lineage: 1})

	// Collecting the task output drops its lineage ref to X.
	zLocal, err := e.AcquireLocal("Z", nodeA)
	if err != nil {
		t.Fatalf("AcquireLocal Z: %v", err)
	}
	if err := e.ReleaseLocal(zLocal); err != nil {
		t.Fatalf("ReleaseLocal Z: %v", err)
	}
	if e.IsAlive("Z") {
		t.Fatal("Z should be collected after its last local ref is released")
	}
	wantRefs(t, e, "X", RefCounts{Borrowed: 1, Nested: 1})

	if err := e.ReleaseCarrier("Y"); err != nil {
		t.Fatalf("ReleaseCarrier: %v", err)
	}
	wantRefs(t, e, "X", RefCounts{Borrowed: 1})
	if !e.IsAlive("X") {
		t.Fatal("X collected before outstanding borrow returned")
	}

	if err := e.ReturnBorrow(xBorrow); err != nil {
		t.Fatalf("ReturnBorrow B: %v", err)
	}
	if e.IsAlive("X") {
		t.Fatal("X should be collected at zero refs")
	}
	if locs := e.Locations("X"); len(locs) != 0 {
		t.Fatalf("collected X still has replicas: %v", locs)
	}
	info, ok := e.NodeInfo(nodeA)
	if !ok || info.Used != 0 {
		t.Fatalf("node-a usage = %+v, want 0", info)
	}
}

func TestMultiLevelNestedBorrowChainDelaysGC(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	mustObject(t, e, nodeB, "Y", 10)
	mustObject(t, e, nodeC, "Z", 10)

	yLocal, err := e.AcquireLocal("Y", nodeB)
	if err != nil {
		t.Fatalf("AcquireLocal Y: %v", err)
	}
	xBorrow, err := e.Borrow("X", nodeB)
	if err != nil {
		t.Fatalf("Borrow X: %v", err)
	}
	if err := e.NestBorrow(xBorrow, "Y"); err != nil {
		t.Fatalf("Nest X in Y: %v", err)
	}

	yBorrow, err := e.Borrow("Y", nodeC)
	if err != nil {
		t.Fatalf("Borrow Y: %v", err)
	}
	if err := e.ReleaseLocal(yLocal); err != nil {
		t.Fatalf("ReleaseLocal Y: %v", err)
	}
	if !e.IsAlive("Y") {
		t.Fatal("Y collected while borrowed by C")
	}
	if err := e.NestBorrow(yBorrow, "Z"); err != nil {
		t.Fatalf("Nest Y in Z: %v", err)
	}
	zLocal, err := e.AcquireLocal("Z", nodeC)
	if err != nil {
		t.Fatalf("AcquireLocal Z: %v", err)
	}

	wantRefs(t, e, "X", RefCounts{Nested: 1})
	wantRefs(t, e, "Y", RefCounts{Nested: 1})
	wantRefs(t, e, "Z", RefCounts{Local: 1})
	chain := e.ContainmentChain("X")
	if len(chain) != 2 {
		t.Fatalf("containment chain length = %d, want 2: %+v", len(chain), chain)
	}
	if chain[0].Carrier != "Y" || chain[1].Carrier != "Z" {
		t.Fatalf("containment chain = %+v, want X->Y->Z", chain)
	}
	if xBorrow.ContainedIn == nil || xBorrow.ContainedIn.Carrier != "Y" {
		t.Fatalf("borrow token lost ContainedIn: %+v", xBorrow.ContainedIn)
	}

	// Releasing Z's contents cascades Y -> X while Z itself still has a ref.
	if err := e.ReleaseCarrier("Z"); err != nil {
		t.Fatalf("ReleaseCarrier Z: %v", err)
	}
	if e.IsAlive("X") {
		t.Fatal("X collected before its carrier chain unwound")
	}
	if e.IsAlive("Y") {
		t.Fatal("Y should be collected when Z releases it")
	}
	if !e.IsAlive("Z") {
		t.Fatal("Z should survive because it still has a local ref")
	}
	if err := e.ReleaseLocal(zLocal); err != nil {
		t.Fatalf("ReleaseLocal Z: %v", err)
	}
	if e.IsAlive("Z") {
		t.Fatal("Z should be collected after its local ref is released")
	}
}

func TestCarrierOwnerFailureUnwindsNestedChain(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "X", 10, nodeA)
	mustObject(t, e, nodeB, "Y", 10)
	mustObject(t, e, nodeC, "Z", 10)

	xBorrow, err := e.Borrow("X", nodeB)
	if err != nil {
		t.Fatalf("Borrow X: %v", err)
	}
	if err := e.NestBorrow(xBorrow, "Y"); err != nil {
		t.Fatalf("Nest X: %v", err)
	}
	yBorrow, err := e.Borrow("Y", nodeC)
	if err != nil {
		t.Fatalf("Borrow Y: %v", err)
	}
	if err := e.NestBorrow(yBorrow, "Z"); err != nil {
		t.Fatalf("Nest Y: %v", err)
	}
	if !e.IsAlive("X") || !e.IsAlive("Y") || !e.IsAlive("Z") {
		t.Fatal("all chain members should be alive before carrier owner fails")
	}

	report, err := e.FailNode(nodeC)
	if err != nil {
		t.Fatalf("FailNode C: %v", err)
	}
	if got, want := report.OwnerLostObjects, []ObjectID{"Z"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("owner lost = %v, want [Z]", got)
	}
	if e.IsAlive("X") || e.IsAlive("Y") {
		t.Fatal("X and Y should unwind after the carrier owner Z fails")
	}
}

func TestDirectoryCapacitySpillAndNodeFailureCleanup(t *testing.T) {
	e := NewEngine(WithAutoPlan(false))
	if err := e.AddNode("storage", 100); err != nil {
		t.Fatal(err)
	}
	if err := e.AddNode("owner", 0); err != nil {
		t.Fatal(err)
	}
	mustObject(t, e, "owner", "A", 60)
	mustObject(t, e, "owner", "B", 60)
	mustObject(t, e, "owner", "C", 80)

	if err := e.PutReplica("A", "storage"); err != nil {
		t.Fatal(err)
	}
	if err := e.PutReplica("B", "storage"); err != nil {
		t.Fatal(err)
	}
	if err := e.PutReplica("C", "storage"); err != nil {
		t.Fatal(err)
	}
	storage, _ := e.NodeInfo("storage")
	if storage.Used != 60 {
		t.Fatalf("storage used = %d, want 60 with B and C spilled", storage.Used)
	}
	if info, _ := e.ObjectInfo("A"); info.Spilled {
		t.Fatal("A should be resident")
	}
	if info, _ := e.ObjectInfo("B"); !info.Spilled {
		t.Fatal("B should be spill-marked")
	}

	if err := e.SpillObject("A"); err != nil {
		t.Fatal(err)
	}
	storage, _ = e.NodeInfo("storage")
	if storage.Used != 0 {
		t.Fatalf("storage used after spill = %d, want 0", storage.Used)
	}
	if info, _ := e.ObjectInfo("A"); !info.Spilled {
		t.Fatal("A should be spill-marked after SpillObject")
	}

	// D has a second replica, so storage failure must not mark it lost.
	mustObject(t, e, "owner", "D", 5)
	if err := e.PutReplica("D", "storage"); err != nil {
		t.Fatal(err)
	}
	if err := e.PutReplica("D", "owner"); err != nil {
		t.Fatal(err)
	}

	report, err := e.FailNode("storage")
	if err != nil {
		t.Fatalf("FailNode: %v", err)
	}
	if got, want := report.LostObjects, []ObjectID{"A", "B", "C"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("lost objects = %v, want %v", got, want)
	}
	for _, id := range []ObjectID{"A", "B", "C"} {
		if locs := e.Locations(id); len(locs) != 0 {
			t.Fatalf("%s still located on %v", id, locs)
		}
	}
	if info, _ := e.ObjectInfo("D"); info.Lost {
		t.Fatal("D still has a live replica and must not be lost")
	}
	if got := e.Locations("D"); !reflect.DeepEqual(got, []NodeID{"owner"}) {
		t.Fatalf("D locations = %v, want [owner]", got)
	}
	storage, _ = e.NodeInfo("storage")
	if storage.Alive || storage.Used != 0 || len(storage.Replicas) != 0 {
		t.Fatalf("failed storage node not cleaned: %+v", storage)
	}
}

func TestLineageRetentionCascadesFromCollectedOutput(t *testing.T) {
	e := mustEngine(t)
	mustObject(t, e, nodeA, "S", 10, nodeA)

	mustSubmit(t, e, taskSpec("T1", nodeA, []ObjectID{"S"}, []ObjectID{"A1"}))
	mustFinish(t, e, "T1", nodeA)
	mustSubmit(t, e, taskSpec("T2", nodeA, []ObjectID{"A1"}, []ObjectID{"B1"}))
	mustFinish(t, e, "T2", nodeA)

	if !e.IsAlive("S") || !e.IsAlive("A1") || !e.IsAlive("B1") {
		t.Fatal("lineage chain should retain S, A1, B1")
	}
	bLocal, err := e.AcquireLocal("B1", nodeA)
	if err != nil {
		t.Fatal(err)
	}
	if err := e.ReleaseLocal(bLocal); err != nil {
		t.Fatal(err)
	}
	for _, id := range []ObjectID{"B1", "A1", "S"} {
		if e.IsAlive(id) {
			t.Fatalf("%s should be cascade-collected after B1 dies", id)
		}
	}
}

func TestPendingOutputSurvivesLineageTeardown(t *testing.T) {
	e := mustEngine(t)
	mustSubmit(t, e, taskSpec("producer", nodeA, nil, []ObjectID{"A"}))
	mustSubmit(t, e, taskSpec("consumer", nodeA, []ObjectID{"A"}, []ObjectID{"B"}))

	if err := e.FailTask("consumer", errors.New("consumer failed")); err != nil {
		t.Fatalf("FailTask: %v", err)
	}
	info, _ := e.ObjectInfo("A")
	if !info.Alive || !info.Pending {
		t.Fatalf("pending producer output was collected during consumer teardown: %+v", info)
	}
	mustFinish(t, e, "producer", nodeA)
	info, _ = e.ObjectInfo("A")
	if !info.Alive || info.Pending || !reflect.DeepEqual(info.Locations, []NodeID{nodeA}) {
		t.Fatalf("producer output not materialized: %+v", info)
	}
}
