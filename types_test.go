package crdt_test

import (
	"errors"
	"reflect"
	"testing"

	"prescreen.local/ps-f7bb950eae"
)

func TestVersionVectorOperations(t *testing.T) {
	a := crdt.NewVersionVector()
	a.Observe(crdt.Dot{Replica: "a", Counter: 3})
	a.Observe(crdt.Dot{Replica: "a", Counter: 1})

	b := crdt.VersionVector{"a": 2, "b": 4}
	if !a.Covers(crdt.Dot{Replica: "a", Counter: 3}) {
		t.Fatal("a should cover its own observed dot")
	}
	if a.Covers(crdt.Dot{Replica: "b", Counter: 1}) {
		t.Fatal("a should not cover b's event")
	}
	if !b.Dominates(crdt.VersionVector{"a": 2, "b": 3}) {
		t.Fatal("b should dominate a smaller context")
	}

	merged := a.Merge(b)
	if got, want := merged, (crdt.VersionVector{"a": 3, "b": 4}); !reflect.DeepEqual(got, want) {
		t.Fatalf("merged = %v, want %v", got, want)
	}
	if a.Get("b") != 0 {
		t.Fatal("Merge must not mutate the receiver")
	}

	minimum := crdt.MinVersionVector(crdt.VersionVector{"a": 3}, crdt.VersionVector{"a": 1, "b": 2})
	if got, want := minimum, (crdt.VersionVector{"a": 1, "b": 0}); !reflect.DeepEqual(got, want) {
		t.Fatalf("minimum = %v, want %v", got, want)
	}

	a.MergeInPlace(b)
	if !a.Equal(merged) {
		t.Fatalf("MergeInPlace result = %v, want %v", a, merged)
	}
}

func TestSequenceErrorsAndAliases(t *testing.T) {
	r := crdt.NewRGA("a")
	r.Append("x")

	if _, err := r.Insert(-1, "bad"); !errors.Is(err, crdt.ErrIndexOutOfRange) {
		t.Fatalf("Insert(-1) error = %v, want ErrIndexOutOfRange", err)
	}
	if _, err := r.Insert(2, "bad"); !errors.Is(err, crdt.ErrIndexOutOfRange) {
		t.Fatalf("Insert(2) error = %v, want ErrIndexOutOfRange", err)
	}
	if _, err := r.InsertAfter(crdt.Dot{Replica: "missing", Counter: 1}, "bad"); !errors.Is(err, crdt.ErrUnknownAnchor) {
		t.Fatalf("InsertAfter(unknown) error = %v, want ErrUnknownAnchor", err)
	}
	if _, err := r.Delete(1); !errors.Is(err, crdt.ErrIndexOutOfRange) {
		t.Fatalf("Delete(1) error = %v, want ErrIndexOutOfRange", err)
	}
	if _, err := r.InsertAt(0, "y"); err != nil {
		t.Fatal(err)
	}
	if _, err := r.DeleteAt(0); err != nil {
		t.Fatal(err)
	}
	if got, want := r.Text(), "x"; got != want {
		t.Fatalf("text = %q, want %q", got, want)
	}

	set := crdt.NewORSet("a")
	set.AddValue("x")
	if !set.RemoveValue("x") || set.Elements() == nil {
		t.Fatal("OR-Set aliases failed")
	}
}

func TestInvalidSnapshotsAreRejected(t *testing.T) {
	set := crdt.NewORSet("a")
	if err := set.MergeState(crdt.ORSetState{Adds: []crdt.ORSetEntry{{Value: "x"}}}); !errors.Is(err, crdt.ErrInvalidState) {
		t.Fatalf("OR-Set invalid state error = %v, want ErrInvalidState", err)
	}

	r := crdt.NewRGA("a")
	if err := r.MergeState(crdt.RGAState{Nodes: []crdt.RGANode{{Value: "x"}}}); !errors.Is(err, crdt.ErrInvalidState) {
		t.Fatalf("RGA invalid state error = %v, want ErrInvalidState", err)
	}
}
