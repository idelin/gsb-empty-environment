package cassandra

import "testing"

func TestCompareCellsTieBreaks(t *testing.T) {
	live := Cell{Timestamp: 10, Value: []byte("a")}
	newer := Cell{Timestamp: 11, Value: []byte("a")}
	tombstone := Cell{Timestamp: 10, IsTombstone: true}
	liveB := Cell{Timestamp: 10, Value: []byte("b")}

	if got := compareCells(newer, live); got <= 0 {
		t.Fatalf("newer timestamp must win, compare=%d", got)
	}
	// Same timestamp: tombstone beats a live write.
	if got := compareCells(tombstone, live); got <= 0 {
		t.Fatalf("tombstone must win equal-timestamp live write, compare=%d", got)
	}
	if got := compareCells(live, tombstone); got >= 0 {
		t.Fatalf("live write must lose to equal-timestamp tombstone, compare=%d", got)
	}
	// Same timestamp and kind: larger byte value wins.
	if got := compareCells(liveB, live); got <= 0 {
		t.Fatalf("value \"b\" must win value \"a\" at equal timestamp, compare=%d", got)
	}
	equal := Cell{Timestamp: 10, Value: []byte("a")}
	if compareCells(live, equal) != 0 {
		t.Fatal("identical cells must compare equal")
	}
}

func TestMergeRowLWWAndTombstone(t *testing.T) {
	base := Row{
		"c1": {Timestamp: 5, Value: []byte("old")},
		"c2": {Timestamp: 7, Value: []byte("keep")},
	}
	incoming := Row{
		"c1": {Timestamp: 5, IsTombstone: true},
		"c2": {Timestamp: 6, Value: []byte("stale")},
		"c3": {Timestamp: 9, Value: []byte("new")},
	}
	merged := MergeRow(base, incoming)

	if !merged["c1"].IsTombstone {
		t.Fatal("equal-timestamp tombstone must replace live write")
	}
	if string(merged["c2"].Value) != "keep" {
		t.Fatalf("older write must not overwrite newer cell, got %q", merged["c2"].Value)
	}
	if string(merged["c3"].Value) != "new" {
		t.Fatal("missing column must be added")
	}
	// Inputs stay untouched.
	if base["c1"].IsTombstone {
		t.Fatal("MergeRow mutated its base argument")
	}
}

func TestMutationApplyIdempotentAndDiff(t *testing.T) {
	row := Row{}
	mutation := Mutation{Key: "k", Cells: map[string]Cell{
		"c1": {Timestamp: 10, Value: []byte("v10")},
	}}
	if !mutation.Apply(row) {
		t.Fatal("first application must report a change")
	}
	if mutation.Apply(row) {
		t.Fatal("re-applying the identical mutation must be idempotent")
	}

	older := Mutation{Key: "k", Cells: map[string]Cell{
		"c1": {Timestamp: 5, Value: []byte("v5")},
	}}
	if older.Apply(row) {
		t.Fatal("an older mutation must not change the row")
	}

	target := Row{"c1": {Timestamp: 5, Value: []byte("v5")}}
	merged := Row{
		"c1": {Timestamp: 10, Value: []byte("v10")},
		"c2": {Timestamp: 10, Value: []byte("v2")},
	}
	patch := DiffMutation("k", merged, target)
	if len(patch.Cells) != 2 {
		t.Fatalf("minimal diff must contain both missing/stale columns, got %d", len(patch.Cells))
	}
	if patch.Apply(target); !reflectDeepEqualRow(target, merged) {
		t.Fatal("applying the diff must converge target to merged")
	}
}

func TestDigestDeterministicAndSensitive(t *testing.T) {
	rowA := Row{"b": {Timestamp: 1, Value: []byte("x")}, "a": {Timestamp: 2, Value: []byte("y")}}
	rowB := Row{"a": {Timestamp: 2, Value: []byte("y")}, "b": {Timestamp: 1, Value: []byte("x")}}
	if rowA.Digest() != rowB.Digest() {
		t.Fatal("map iteration order must not change the digest")
	}
	rowC := Row{"a": {Timestamp: 2, Value: []byte("z")}, "b": {Timestamp: 1, Value: []byte("x")}}
	if rowA.Digest() == rowC.Digest() {
		t.Fatal("different values must produce different digests")
	}
	rowD := Row{"a": {Timestamp: 2, IsTombstone: true}, "b": {Timestamp: 1, Value: []byte("x")}}
	if rowA.Digest() == rowD.Digest() {
		t.Fatal("a tombstone must change the digest")
	}
}

func reflectDeepEqualRow(a, b Row) bool {
	if len(a) != len(b) {
		return false
	}
	for column, cellA := range a {
		cellB, ok := b[column]
		if !ok {
			return false
		}
		if cellA.Timestamp != cellB.Timestamp || cellA.IsTombstone != cellB.IsTombstone ||
			string(cellA.Value) != string(cellB.Value) {
			return false
		}
	}
	return true
}
