package lsm

import (
	"reflect"
	"testing"
)

// TestFragmenterThreeWayOverlap fragments three overlapping range
// tombstones and checks the exact non-overlapping, ordered result.
func TestFragmenterThreeWayOverlap(t *testing.T) {
	var f Fragmenter
	f.Add("a", "f", 10)
	f.Add("c", "h", 7)
	f.Add("e", "j", 3)
	got := f.Finish()
	want := []Fragment{
		{Start: "a", End: "c", SeqNums: []uint64{10}},
		{Start: "c", End: "e", SeqNums: []uint64{10, 7}},
		{Start: "e", End: "f", SeqNums: []uint64{10, 7, 3}},
		{Start: "f", End: "h", SeqNums: []uint64{7, 3}},
		{Start: "h", End: "j", SeqNums: []uint64{3}},
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("fragments mismatch:\n got=%+v\nwant=%+v", got, want)
	}
	for i := 1; i < len(got); i++ {
		if got[i-1].End > got[i].Start {
			t.Fatalf("fragments overlap: %+v vs %+v", got[i-1], got[i])
		}
	}
}

// TestFragmenterCovered checks coverage queries at various read sequences.
func TestFragmenterCovered(t *testing.T) {
	frags := FragmentTombstones([]RangeTombstone{
		{Start: "a", End: "f", Seq: 10},
		{Start: "c", End: "h", Seq: 7},
		{Start: "e", End: "j", Seq: 3},
	})
	cases := []struct {
		key     string
		readSeq uint64
		want    bool
	}{
		{"b", 9, false}, // only tombstone @10 covers "b", not yet visible
		{"b", 10, true}, // tombstone @10 visible
		{"d", 6, false}, // covering seqs {10,7}, both > 6
		{"d", 7, true},  // tombstone @7 visible
		{"e", 2, false}, // covering seqs {10,7,3}, all > 2
		{"e", 3, true},  // tombstone @3 visible
		{"g", 2, false}, // covering seqs {7,3}, both > 2
		{"g", 6, true},  // tombstone @3 visible
		{"g", 7, true},
		{"i", 3, true},    // only tombstone @3 covers "i"
		{"z", 100, false}, // outside every fragment
		{"", 100, false},  // before the first fragment
	}
	for _, c := range cases {
		if got := Covered(frags, c.key, c.readSeq); got != c.want {
			t.Errorf("Covered(%q, %d) = %v, want %v", c.key, c.readSeq, got, c.want)
		}
	}
}

// TestFragmenterAdjacentAndNested covers adjacent and fully nested
// tombstones.
func TestFragmenterAdjacentAndNested(t *testing.T) {
	frags := FragmentTombstones([]RangeTombstone{
		{Start: "a", End: "m", Seq: 5},
		{Start: "m", End: "z", Seq: 5},
		{Start: "d", End: "g", Seq: 9},
	})
	want := []Fragment{
		{Start: "a", End: "d", SeqNums: []uint64{5}},
		{Start: "d", End: "g", SeqNums: []uint64{9, 5}},
		{Start: "g", End: "m", SeqNums: []uint64{5}},
		{Start: "m", End: "z", SeqNums: []uint64{5}},
	}
	if !reflect.DeepEqual(frags, want) {
		t.Fatalf("fragments mismatch:\n got=%+v\nwant=%+v", frags, want)
	}
	if !Covered(frags, "e", 9) {
		t.Fatalf("expected nested tombstone @9 to cover at seq 9")
	}
	if !Covered(frags, "e", 6) || !Covered(frags, "e", 5) || Covered(frags, "e", 4) {
		t.Fatalf("outer tombstone @5 visibility wrong")
	}
}
