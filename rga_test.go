package crdt_test

import (
	"math/rand"
	"reflect"
	"testing"

	"prescreen.local/ps-f7bb950eae"
)

func TestRGASequentialInsertAndDelete(t *testing.T) {
	r := crdt.NewRGA("a")
	if _, err := r.Insert(0, "a"); err != nil {
		t.Fatal(err)
	}
	if _, err := r.Append("b"); err != nil {
		t.Fatal(err)
	}
	if _, err := r.Append("c"); err != nil {
		t.Fatal(err)
	}
	if got, want := r.Text(), "abc"; got != want {
		t.Fatalf("text = %q, want %q", got, want)
	}

	if _, err := r.Insert(1, "x"); err != nil {
		t.Fatal(err)
	}
	if got, want := r.Text(), "axbc"; got != want {
		t.Fatalf("text = %q, want %q", got, want)
	}
	if _, err := r.Insert(3, "y"); err != nil {
		t.Fatal(err)
	}
	if got, want := r.Text(), "axbyc"; got != want {
		t.Fatalf("text = %q, want %q", got, want)
	}

	if _, err := r.Delete(2); err != nil {
		t.Fatal(err)
	}
	if got, want := r.Text(), "axyc"; got != want {
		t.Fatalf("text after delete = %q, want %q", got, want)
	}
	if r.Len() != 4 || r.NodeCount() != 5 || r.TombstoneCount() != 1 {
		t.Fatalf("unexpected counters: len=%d nodes=%d tombstones=%d",
			r.Len(), r.NodeCount(), r.TombstoneCount())
	}
}

func TestRGAConcurrentSameAnchorDeterministicOrder(t *testing.T) {
	base := crdt.NewRGA("base")
	if _, err := base.Append("0"); err != nil {
		t.Fatal(err)
	}

	a := crdt.NewRGA("a")
	b := crdt.NewRGA("b")
	if err := a.Merge(base); err != nil {
		t.Fatal(err)
	}
	if err := b.Merge(base); err != nil {
		t.Fatal(err)
	}
	anchor, ok := a.DotAt(0)
	if !ok {
		t.Fatal("missing anchor")
	}

	if _, err := a.InsertAfter(anchor, "a"); err != nil {
		t.Fatal(err)
	}
	if _, err := b.InsertAfter(anchor, "b"); err != nil {
		t.Fatal(err)
	}
	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}

	// Equal Lamport timestamps are broken by ascending replica ID.
	if got, want := a.Text(), "0ab"; got != want {
		t.Fatalf("a text = %q, want %q", got, want)
	}
	if got, want := b.Text(), "0ab"; got != want {
		t.Fatalf("b text = %q, want %q", got, want)
	}

	// c has observed the concurrent inserts and therefore gets a larger
	// Lamport timestamp. Descending timestamp places c first at this anchor.
	c := crdt.NewRGA("c")
	if err := c.Merge(a); err != nil {
		t.Fatal(err)
	}
	anchor, ok = c.DotAt(0)
	if !ok {
		t.Fatal("missing anchor")
	}
	if _, err := c.InsertAfter(anchor, "c"); err != nil {
		t.Fatal(err)
	}
	for _, replica := range []*crdt.RGA{a, b} {
		if err := replica.Merge(c); err != nil {
			t.Fatal(err)
		}
	}
	if err := c.Merge(a); err != nil {
		t.Fatal(err)
	}
	for _, replica := range []*crdt.RGA{a, b, c} {
		if got, want := replica.Text(), "0cab"; got != want {
			t.Fatalf("%s text = %q, want %q", replica.ReplicaID(), got, want)
		}
	}
}

func TestRGAChildBeforeParentConverges(t *testing.T) {
	source := crdt.NewRGA("source")
	for _, value := range []string{"root", "a", "b"} {
		if _, err := source.Append(value); err != nil {
			t.Fatal(err)
		}
	}
	state := source.State()
	rootID := nodeIDByValue(t, state, "root")
	aID := nodeIDByValue(t, state, "a")
	bID := nodeIDByValue(t, state, "b")

	target := crdt.NewRGA("target")
	childFirst := crdt.RGAState{
		Context: state.Context,
		Nodes: []crdt.RGANode{
			{ID: bID, Parent: aID, Timestamp: timestampByID(t, state, bID), Value: "b"},
		},
	}
	if err := target.MergeState(childFirst); err != nil {
		t.Fatal(err)
	}
	if got, want := target.Text(), "b"; got != want {
		t.Fatalf("temporary orphan text = %q, want %q", got, want)
	}

	parents := crdt.RGAState{
		Context: state.Context,
		Nodes: []crdt.RGANode{
			{ID: rootID, Timestamp: timestampByID(t, state, rootID), Value: "root"},
			{ID: aID, Parent: rootID, Timestamp: timestampByID(t, state, aID), Value: "a"},
		},
	}
	if err := target.MergeState(parents); err != nil {
		t.Fatal(err)
	}
	if got, want := target.Text(), "rootab"; got != want {
		t.Fatalf("text after parent arrival = %q, want %q", got, want)
	}
	if got, want := target.State(), state; !reflect.DeepEqual(got, want) {
		t.Fatalf("state mismatch after out-of-order merge:\n got %+v\nwant %+v", got, want)
	}
}

func TestRGADeltaIncrementalAndIdempotent(t *testing.T) {
	source := crdt.NewRGA("source")
	target := crdt.NewRGA("target")
	for _, value := range []string{"a", "b", "c"} {
		if _, err := source.Append(value); err != nil {
			t.Fatal(err)
		}
	}
	if err := target.ApplyDelta(source.Delta(crdt.NewVersionVector())); err != nil {
		t.Fatal(err)
	}
	assertRGAsEqual(t, source, target)

	targetContext := target.Context()
	if _, err := source.Delete(1); err != nil {
		t.Fatal(err)
	}
	deleteDelta := source.Delta(targetContext)
	if len(deleteDelta.Nodes) != 0 {
		t.Fatalf("delete-only delta unexpectedly contains nodes: %+v", deleteDelta.Nodes)
	}
	if len(deleteDelta.Tombstones) != 1 {
		t.Fatalf("delete-only delta has %d tombstones, want 1", len(deleteDelta.Tombstones))
	}

	if _, err := source.Append("d"); err != nil {
		t.Fatal(err)
	}
	incremental := source.Delta(targetContext)
	if len(incremental.Nodes) != 1 || incremental.Nodes[0].Value != "d" {
		t.Fatalf("expected only the new d node, got %+v", incremental.Nodes)
	}
	if len(incremental.Tombstones) != 1 {
		t.Fatalf("expected one tombstone, got %+v", incremental.Tombstones)
	}

	// Newer delta first, then the older one, with duplicates.
	for _, delta := range []crdt.RGADelta{incremental, deleteDelta, incremental, deleteDelta} {
		if err := target.ApplyDelta(delta); err != nil {
			t.Fatal(err)
		}
	}
	assertRGAsEqual(t, source, target)
	if got, want := target.Text(), "acd"; got != want {
		t.Fatalf("text = %q, want %q", got, want)
	}
}

func TestRGAGCPreventsResurrectionAfterCoverage(t *testing.T) {
	a := crdt.NewRGA("a")
	b := crdt.NewRGA("b")
	for _, value := range []string{"x", "y"} {
		if _, err := a.Append(value); err != nil {
			t.Fatal(err)
		}
	}
	stale := a.State()
	deletedID := nodeIDByValue(t, stale, "x")

	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}
	if !b.DeleteID(deletedID) {
		t.Fatal("delete failed")
	}
	if pruned := b.PruneTombstones(rgaActive(a, b)); pruned != 0 {
		t.Fatalf("GC ran before a observed the deletion: pruned=%d", pruned)
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if pruned := b.PruneTombstones(rgaActive(a, b)); pruned != 1 {
		t.Fatalf("expected one collected tombstone, got %d", pruned)
	}
	if b.TombstoneCount() != 0 || b.PrunedCount() != 1 {
		t.Fatalf("unexpected GC bookkeeping: tombstones=%d pruned=%d",
			b.TombstoneCount(), b.PrunedCount())
	}

	// The structural node must remain usable as an anchor.
	if _, err := b.InsertAfter(deletedID, "z"); err != nil {
		t.Fatalf("deleted node is no longer a valid anchor: %v", err)
	}

	if err := b.MergeState(stale); err != nil {
		t.Fatal(err)
	}
	if got, want := b.Text(), "zy"; got != want {
		t.Fatalf("text after stale merge = %q, want %q", got, want)
	}
	if b.NodeCount() != 3 {
		t.Fatalf("structural node was discarded: nodes=%d", b.NodeCount())
	}
}

func TestRGAStateAlgebra(t *testing.T) {
	for seed := int64(0); seed < 25; seed++ {
		rng := rand.New(rand.NewSource(seed))
		replicas := []*crdt.RGA{
			crdt.NewRGA("a"),
			crdt.NewRGA("b"),
			crdt.NewRGA("c"),
		}
		values := []string{"x", "y", "z"}

		for step := 0; step < 80; step++ {
			replica := replicas[rng.Intn(len(replicas))]
			if rng.Float64() < 0.7 || replica.Len() == 0 {
				if _, err := replica.Insert(rng.Intn(replica.Len()+1), values[rng.Intn(len(values))]); err != nil {
					t.Fatal(err)
				}
			} else {
				if _, err := replica.Delete(rng.Intn(replica.Len())); err != nil {
					t.Fatal(err)
				}
			}

			if rng.Float64() < 0.25 {
				peer := replicas[rng.Intn(len(replicas))]
				if err := replica.Merge(peer); err != nil {
					t.Fatal(err)
				}
			}
			if rng.Float64() < 0.08 {
				replica.GC(rgaActive(replicas...))
			}
		}

		s1 := replicas[0].State()
		s2 := replicas[1].State()
		s3 := replicas[2].State()

		ab := mustMergeRGAStates(t, "ab", s1, s2)
		ba := mustMergeRGAStates(t, "ba", s2, s1)
		if !reflect.DeepEqual(ab, ba) {
			t.Fatalf("seed %d: RGA merge is not commutative", seed)
		}

		left := mustMergeRGAStates(t, "left", ab, s3)
		bc := mustMergeRGAStates(t, "bc", s2, s3)
		right := mustMergeRGAStates(t, "right", s1, bc)
		if !reflect.DeepEqual(left, right) {
			t.Fatalf("seed %d: RGA merge is not associative", seed)
		}
		if !reflect.DeepEqual(ab, mustMergeRGAStates(t, "idem", ab, ab)) {
			t.Fatalf("seed %d: RGA merge is not idempotent", seed)
		}
	}
}

func assertRGAsEqual(t *testing.T, expected, actual *crdt.RGA) {
	t.Helper()
	if got, want := actual.Values(), expected.Values(); !reflect.DeepEqual(got, want) {
		t.Fatalf("values mismatch: got %v, want %v", got, want)
	}
	if got, want := actual.State(), expected.State(); !reflect.DeepEqual(got, want) {
		t.Fatalf("state mismatch:\n got %+v\nwant %+v", got, want)
	}
}

func mustMergeRGAStates(t *testing.T, id string, states ...crdt.RGAState) crdt.RGAState {
	t.Helper()
	merged := crdt.NewRGA(crdt.ReplicaID(id))
	for _, state := range states {
		if err := merged.MergeState(state); err != nil {
			t.Fatal(err)
		}
	}
	return merged.State()
}

func rgaActive(replicas ...*crdt.RGA) map[crdt.ReplicaID]crdt.VersionVector {
	active := make(map[crdt.ReplicaID]crdt.VersionVector, len(replicas))
	for _, replica := range replicas {
		active[replica.ReplicaID()] = replica.Context()
	}
	return active
}

func nodeIDByValue(t *testing.T, state crdt.RGAState, value string) crdt.Dot {
	t.Helper()
	for _, node := range state.Nodes {
		if node.Value == value {
			return node.ID
		}
	}
	t.Fatalf("node with value %q not found", value)
	return crdt.Dot{}
}

func timestampByID(t *testing.T, state crdt.RGAState, id crdt.Dot) uint64 {
	t.Helper()
	for _, node := range state.Nodes {
		if node.ID == id {
			return node.Timestamp
		}
	}
	t.Fatalf("node %+v not found", id)
	return 0
}
