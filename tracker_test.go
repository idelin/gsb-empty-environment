package scheduler

import "testing"

func TestMapOutputTrackerFirstWriterWinsAndInvalidate(t *testing.T) {
	tr := NewMapOutputTracker()
	first := MapOutput{Stage: 0, Partition: 1, Attempt: 1, Epoch: 1, Executor: "e1"}
	if !tr.Commit(first) {
		t.Fatal("first commit was rejected")
	}
	second := MapOutput{Stage: 0, Partition: 1, Attempt: 2, Epoch: 1, Executor: "e2"}
	if tr.Commit(second) {
		t.Fatal("second commit overwrote the first writer")
	}
	if got, _ := tr.Lookup(0, 1); got.Attempt != 1 || got.Executor != "e1" {
		t.Fatalf("lookup = %+v, want first output", got)
	}

	if _, ok := tr.Invalidate(0, 1); !ok {
		t.Fatal("invalidate did not remove the output")
	}
	third := MapOutput{Stage: 0, Partition: 1, Attempt: 3, Epoch: 2, Executor: "e3"}
	if !tr.Commit(third) {
		t.Fatal("commit after invalidation was rejected")
	}
	if got, _ := tr.Lookup(0, 1); got.Attempt != 3 || got.Epoch != 2 {
		t.Fatalf("lookup = %+v, want recomputed output", got)
	}

	if !tr.Commit(MapOutput{Stage: 0, Partition: 0, Attempt: 4, Epoch: 2, Executor: "e3"}) {
		t.Fatal("commit partition 0 failed")
	}
	if !tr.Commit(MapOutput{Stage: 0, Partition: 2, Attempt: 5, Epoch: 2, Executor: "e4"}) {
		t.Fatal("commit partition 2 failed")
	}
	onE3 := tr.OutputsOnExecutor(0, "e3")
	if len(onE3) != 2 || onE3[0] != 0 || onE3[1] != 1 {
		t.Fatalf("outputs on e3 = %v, want [0 1]", onE3)
	}
	missing := tr.Missing(0, []PartitionID{0, 1, 2, 3})
	if len(missing) != 1 || missing[0] != 3 {
		t.Fatalf("missing = %v, want [3]", missing)
	}
	removed := tr.InvalidateAll(0)
	if len(removed) != 3 || tr.Count(0) != 0 {
		t.Fatalf("invalidate all removed %d, count=%d", len(removed), tr.Count(0))
	}
}
