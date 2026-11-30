package lsm

import (
	"testing"
)

func fm(num uint64, size uint64, smallest, largest string) *FileMetadata {
	return &FileMetadata{Number: num, Size: size, Smallest: smallest, Largest: largest}
}

func testOptions() Options {
	return Options{
		L0CompactionTrigger:        4,
		L1Capacity:                 100,
		LevelMultiplier:            10,
		MaxGrandparentOverlapBytes: 1000,
	}
}

func fileNums(files []*FileMetadata) []uint64 {
	var nums []uint64
	for _, f := range files {
		nums = append(nums, f.Number)
	}
	return nums
}

// TestPickCompactionByScore checks size-based scoring and target-level
// overlap expansion.
func TestPickCompactionByScore(t *testing.T) {
	v := &Version{
		NumLevels: 3,
		Files: [][]*FileMetadata{
			{},
			{fm(1, 150, "a", "c"), fm(2, 20, "e", "g")},
			{fm(3, 10, "a", "b"), fm(4, 10, "d", "f"), fm(5, 10, "h", "z")},
		},
	}
	c := v.PickCompaction(testOptions())
	if c == nil {
		t.Fatal("expected a compaction to be picked")
	}
	if c.Level != 1 || c.TargetLevel != 2 {
		t.Fatalf("picked L%d -> L%d, want L1 -> L2", c.Level, c.TargetLevel)
	}
	if got, want := c.Score, 1.7; got != want {
		t.Fatalf("score = %v, want %v", got, want)
	}
	if got := fileNums(c.Inputs[0]); len(got) != 1 || got[0] != 1 {
		t.Fatalf("L1 inputs = %v, want [1]", got)
	}
	// Only file 3 ([a,b]) overlaps the seed range [a,c].
	if got := fileNums(c.Inputs[1]); len(got) != 1 || got[0] != 3 {
		t.Fatalf("L2 overlap inputs = %v, want [3]", got)
	}
	if c.TrivialMove {
		t.Fatal("must not be a trivial move: target level overlaps")
	}
}

// TestPickCompactionBelowThreshold returns nil when no level is over score 1.
func TestPickCompactionBelowThreshold(t *testing.T) {
	v := &Version{
		NumLevels: 2,
		Files: [][]*FileMetadata{
			{fm(1, 10, "a", "b")},
			{fm(2, 50, "a", "z")},
		},
	}
	if c := v.PickCompaction(testOptions()); c != nil {
		t.Fatalf("expected no compaction, got %+v", c)
	}
}

// TestL0TransitiveOverlapClosure checks that picking an L0 file pulls in
// the full transitive overlap closure.
func TestL0TransitiveOverlapClosure(t *testing.T) {
	v := &Version{
		NumLevels: 2,
		Files: [][]*FileMetadata{
			{
				fm(1, 10, "a", "b"),
				fm(2, 10, "b", "d"), // overlaps f1 at "b"
				fm(3, 10, "c", "e"), // overlaps the grown range [a,d]
				fm(4, 10, "x", "z"), // disjoint
				fm(5, 10, "y", "zz"),
			},
			{fm(6, 10, "c", "c9")},
		},
	}
	c := v.PickCompaction(testOptions())
	if c == nil || c.Level != 0 {
		t.Fatalf("expected L0 compaction, got %+v", c)
	}
	got := fileNums(c.Inputs[0])
	want := map[uint64]bool{1: true, 2: true, 3: true}
	if len(got) != len(want) {
		t.Fatalf("L0 closure = %v, want {1,2,3}", got)
	}
	for _, n := range got {
		if !want[n] {
			t.Fatalf("L0 closure = %v, want {1,2,3}", got)
		}
	}
	// The closure range [a,e] overlaps L1 file 6 ([c,c9]).
	if got := fileNums(c.Inputs[1]); len(got) != 1 || got[0] != 6 {
		t.Fatalf("L1 overlap inputs = %v, want [6]", got)
	}
	if c.TrivialMove {
		t.Fatal("multi-file L0 compaction must not be a trivial move")
	}
}

// TestTrivialMove exercises all four trivial-move conditions.
func TestTrivialMove(t *testing.T) {
	newVersion := func(seed *FileMetadata, l2, l3 []*FileMetadata) *Version {
		return &Version{
			NumLevels: 4,
			Files:     [][]*FileMetadata{{}, {seed}, l2, l3},
		}
	}

	// Base case: single file, no L2 overlap, grandparent overlap within
	// budget, tombstones within bounds.
	seed := fm(1, 150, "m", "n")
	seed.HasRangeTombstones = true
	seed.TombstoneSmallest, seed.TombstoneLargest = "m", "n"
	v := newVersion(seed,
		[]*FileMetadata{fm(2, 10, "a", "b")},
		[]*FileMetadata{fm(3, 500, "a", "z")})
	c := v.PickCompaction(testOptions())
	if c == nil || !c.TrivialMove {
		t.Fatalf("expected trivial move, got %+v", c)
	}

	// Grandparent overlap over budget: not trivial.
	v = newVersion(fm(1, 150, "m", "n"),
		[]*FileMetadata{fm(2, 10, "a", "b")},
		[]*FileMetadata{fm(3, 500, "a", "z"), fm(4, 600, "m", "n")})
	if c := v.PickCompaction(testOptions()); c == nil || c.TrivialMove {
		t.Fatalf("grandparent overlap over budget must not be trivial: %+v", c)
	}

	// Range tombstone reaching beyond point-key bounds: not trivial.
	seed = fm(1, 150, "m", "n")
	seed.HasRangeTombstones = true
	seed.TombstoneSmallest, seed.TombstoneLargest = "a", "n"
	v = newVersion(seed,
		[]*FileMetadata{fm(2, 10, "a", "b")},
		[]*FileMetadata{fm(3, 10, "x", "z")})
	if c := v.PickCompaction(testOptions()); c == nil || c.TrivialMove {
		t.Fatalf("out-of-bounds tombstone must not be trivial: %+v", c)
	}

	// Target-level overlap: not trivial.
	v = newVersion(fm(1, 150, "m", "n"),
		[]*FileMetadata{fm(2, 10, "n", "q")},
		nil)
	if c := v.PickCompaction(testOptions()); c == nil || c.TrivialMove {
		t.Fatalf("target-level overlap must not be trivial: %+v", c)
	}
}

// TestHasOverlapBelow checks the bottommost detection helper.
func TestHasOverlapBelow(t *testing.T) {
	v := &Version{
		NumLevels: 3,
		Files: [][]*FileMetadata{
			{},
			{fm(1, 10, "a", "c")},
			{fm(2, 10, "b", "d"), fm(3, 10, "x", "z")},
		},
	}
	if v.HasOverlapBelow(1, "a", "a") {
		t.Fatal("expected no overlap below L1 for [a,a]: L2 files [b,d] and [x,z] are disjoint")
	}
	if !v.HasOverlapBelow(1, "c", "c") {
		t.Fatal("expected overlap below L1 for [c,c] via L2 file [b,d]")
	}
	if v.HasOverlapBelow(1, "m", "n") {
		t.Fatal("expected no overlap below L1 for [m,n]")
	}
	if v.HasOverlapBelow(2, "a", "z") {
		t.Fatal("no level below L2: must report no overlap")
	}
}
