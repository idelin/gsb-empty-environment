package crdt_test

import (
	"math/rand"
	"reflect"
	"testing"

	"prescreen.local/ps-f7bb950eae"
)

func TestORSetConcurrentAddWinsRemove(t *testing.T) {
	a := crdt.NewORSet("a")
	b := crdt.NewORSet("b")

	a.Add("x")
	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}
	if !b.Remove("x") {
		t.Fatal("expected b to observe and remove x")
	}

	// This Add is concurrent with b's Remove and must survive.
	a.Add("x")
	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}

	for _, replica := range []*crdt.ORSet{a, b} {
		if !replica.Contains("x") {
			t.Fatalf("%s lost a concurrent Add", replica.ReplicaID())
		}
	}
}

func TestORSetRemoveOnlyObservedDots(t *testing.T) {
	a := crdt.NewORSet("a")
	b := crdt.NewORSet("b")

	a.Add("x")
	b.Add("x")
	if !a.Remove("x") {
		t.Fatal("a should remove the dot it observed")
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if !a.Contains("x") {
		t.Fatal("b's concurrent Add must survive")
	}

	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}
	if !b.Remove("x") {
		t.Fatal("b should now observe both dots")
	}
	if b.Contains("x") {
		t.Fatal("removing all observed dots must hide x")
	}
	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if a.Contains("x") {
		t.Fatal("tombstone for both dots did not converge")
	}
}

func TestORSetReAddAfterRemove(t *testing.T) {
	set := crdt.NewORSet("a")
	set.Add("x")
	if !set.Remove("x") {
		t.Fatal("remove failed")
	}
	set.Add("x")
	if !set.Contains("x") {
		t.Fatal("a new Add dot must be visible after a Remove")
	}
	if set.TombstoneCount() != 1 {
		t.Fatalf("expected one tombstone, got %d", set.TombstoneCount())
	}
}

func TestORSetDeltaIncrementalAndIdempotent(t *testing.T) {
	source := crdt.NewORSet("source")
	target := crdt.NewORSet("target")

	source.Add("a")
	source.Add("b")
	source.Remove("a")

	delta := source.Delta(crdt.NewVersionVector())
	if err := target.ApplyDelta(delta); err != nil {
		t.Fatal(err)
	}
	assertORSetsEqual(t, source, target)

	// Re-applying the same delta must be a no-op.
	if err := target.ApplyDelta(delta); err != nil {
		t.Fatal(err)
	}
	assertORSetsEqual(t, source, target)

	empty := source.Delta(target.Context())
	if len(empty.Adds) != 0 || len(empty.Tombstones) != 0 {
		t.Fatalf("expected an empty incremental delta, got %+v", empty)
	}

	targetContext := target.Context()
	source.Add("c")
	incremental := source.Delta(targetContext)
	if len(incremental.Adds) != 1 || incremental.Adds[0].Value != "c" {
		t.Fatalf("expected only c in incremental delta, got %+v", incremental.Adds)
	}
	if err := target.ApplyDelta(incremental); err != nil {
		t.Fatal(err)
	}
	assertORSetsEqual(t, source, target)
}

func TestORSetDeltaOutOfOrderAndDuplicated(t *testing.T) {
	source := crdt.NewORSet("source")
	target := crdt.NewORSet("target")

	source.Add("a")
	d1 := source.Delta(crdt.NewVersionVector())
	source.Remove("a")
	d2 := source.Delta(crdt.NewVersionVector())
	source.Add("b")
	d3 := source.Delta(d1.Context)

	// Newer deltas arrive first; d1 and d2 are also duplicated.
	for _, delta := range []crdt.ORSetDelta{d3, d2, d2, d1, d3, d1} {
		if err := target.ApplyDelta(delta); err != nil {
			t.Fatal(err)
		}
	}
	assertORSetsEqual(t, source, target)
}

func TestORSetUnsafeGCWaitsForAllActiveReplicas(t *testing.T) {
	a := crdt.NewORSet("a")
	b := crdt.NewORSet("b")

	a.Add("x")
	stale := a.State()
	if err := b.Merge(a); err != nil {
		t.Fatal(err)
	}
	if !b.Remove("x") {
		t.Fatal("remove failed")
	}

	if pruned := b.PruneTombstones(orActive(a, b)); pruned != 0 {
		t.Fatalf("GC ran before a observed the deletion: pruned=%d", pruned)
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if pruned := b.PruneTombstones(orActive(a, b)); pruned != 1 {
		t.Fatalf("expected one collected tombstone, got %d", pruned)
	}
	if b.TombstoneCount() != 0 || b.PrunedCount() != 1 {
		t.Fatalf("unexpected GC bookkeeping: tombstones=%d pruned=%d",
			b.TombstoneCount(), b.PrunedCount())
	}

	// A delayed duplicate of the pre-delete state must not resurrect x.
	if err := b.MergeState(stale); err != nil {
		t.Fatal(err)
	}
	if b.Contains("x") {
		t.Fatal("pruned tombstone allowed a stale Add to resurrect x")
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if a.Contains("x") {
		t.Fatal("retired-dot marker did not propagate")
	}
}

func TestORSetEmptyActiveSetDoesNotGC(t *testing.T) {
	set := crdt.NewORSet("a")
	set.Add("x")
	set.Remove("x")
	if pruned := set.GC(nil); pruned != 0 {
		t.Fatalf("empty active set must not collect tombstones, pruned=%d", pruned)
	}
}

func TestORSetStateAlgebra(t *testing.T) {
	for seed := int64(0); seed < 25; seed++ {
		rng := rand.New(rand.NewSource(seed))
		replicas := []*crdt.ORSet{
			crdt.NewORSet("a"),
			crdt.NewORSet("b"),
			crdt.NewORSet("c"),
		}
		values := []string{"x", "y", "z"}

		for step := 0; step < 80; step++ {
			replica := replicas[rng.Intn(len(replicas))]
			value := values[rng.Intn(len(values))]
			if rng.Float64() < 0.65 {
				replica.Add(value)
			} else {
				replica.Remove(value)
			}

			if rng.Float64() < 0.25 {
				peer := replicas[rng.Intn(len(replicas))]
				if err := replica.Merge(peer); err != nil {
					t.Fatal(err)
				}
			}
			if rng.Float64() < 0.08 {
				replica.GC(orActive(replicas...))
			}
		}

		s1 := replicas[0].State()
		s2 := replicas[1].State()
		s3 := replicas[2].State()

		ab := mustMergeORStates(t, "ab", s1, s2)
		ba := mustMergeORStates(t, "ba", s2, s1)
		if !reflect.DeepEqual(ab, ba) {
			t.Fatalf("seed %d: OR-Set merge is not commutative", seed)
		}

		left := mustMergeORStates(t, "left", ab, s3)
		bc := mustMergeORStates(t, "bc", s2, s3)
		right := mustMergeORStates(t, "right", s1, bc)
		if !reflect.DeepEqual(left, right) {
			t.Fatalf("seed %d: OR-Set merge is not associative", seed)
		}
		if !reflect.DeepEqual(ab, mustMergeORStates(t, "idem", ab, ab)) {
			t.Fatalf("seed %d: OR-Set merge is not idempotent", seed)
		}
	}
}

func assertORSetsEqual(t *testing.T, expected, actual *crdt.ORSet) {
	t.Helper()
	if got, want := actual.Values(), expected.Values(); !reflect.DeepEqual(got, want) {
		t.Fatalf("values mismatch: got %v, want %v", got, want)
	}
	if got, want := actual.State(), expected.State(); !reflect.DeepEqual(got, want) {
		t.Fatalf("state mismatch:\n got %+v\nwant %+v", got, want)
	}
}

func mustMergeORStates(t *testing.T, id string, states ...crdt.ORSetState) crdt.ORSetState {
	t.Helper()
	merged := crdt.NewORSet(crdt.ReplicaID(id))
	for _, state := range states {
		if err := merged.MergeState(state); err != nil {
			t.Fatal(err)
		}
	}
	return merged.State()
}

func orActive(replicas ...*crdt.ORSet) map[crdt.ReplicaID]crdt.VersionVector {
	active := make(map[crdt.ReplicaID]crdt.VersionVector, len(replicas))
	for _, replica := range replicas {
		active[replica.ReplicaID()] = replica.Context()
	}
	return active
}
