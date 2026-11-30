package lsm

import (
	"fmt"
	"math/rand"
	"reflect"
	"sort"
	"testing"
)

func val(key string, seq uint64, v string) PointRecord {
	return PointRecord{Key: key, Seq: seq, Kind: KindValue, Value: []byte(v)}
}

func del(key string, seq uint64) PointRecord {
	return PointRecord{Key: key, Seq: seq, Kind: KindDelete}
}

func keptSeqs(out []PointRecord) []uint64 {
	var seqs []uint64
	for _, p := range out {
		seqs = append(seqs, p.Seq)
	}
	sort.Slice(seqs, func(i, j int) bool { return seqs[i] < seqs[j] })
	return seqs
}

// TestCompactSnapshotStripes checks that exactly the newest record per
// snapshot stripe survives.
func TestCompactSnapshotStripes(t *testing.T) {
	snapshots := []uint64{5, 10}
	input := []PointRecord{
		val("a", 12, "v12"), val("a", 11, "v11"), // stripe 2: keep 12
		val("a", 9, "v9"), val("a", 6, "v6"), // stripe 1: keep 9
		val("a", 4, "v4"), val("a", 1, "v1"), // stripe 0: keep 4
	}
	out, _ := Compact(input, nil, snapshots, false)
	if got, want := keptSeqs(out), []uint64{4, 9, 12}; !reflect.DeepEqual(got, want) {
		t.Fatalf("kept seqs = %v, want %v", got, want)
	}
}

// TestCompactPointDeleteElision checks that point deletion tombstones are
// elided only in the oldest stripe at the bottommost level.
func TestCompactPointDeleteElision(t *testing.T) {
	input := []PointRecord{del("a", 3), val("a", 1, "v1")}
	// Bottommost, no snapshots: everything is elided.
	out, _ := Compact(input, nil, nil, true)
	if len(out) != 0 {
		t.Fatalf("bottommost, no snapshots: expected full elision, got %+v", out)
	}
	// Non-bottommost: the delete must survive to shadow lower levels.
	out, _ = Compact(input, nil, nil, false)
	if got, want := keptSeqs(out), []uint64{3}; !reflect.DeepEqual(got, want) {
		t.Fatalf("non-bottommost: kept seqs = %v, want %v (delete must survive)", got, want)
	}
	// Snapshot at 2 sits between the delete and the value: both stripes
	// keep their newest record even at the bottommost level.
	out, _ = Compact(input, nil, []uint64{2}, true)
	if got, want := keptSeqs(out), []uint64{1, 3}; !reflect.DeepEqual(got, want) {
		t.Fatalf("bottommost with snapshot between: kept seqs = %v, want %v", got, want)
	}
}

// TestCompactRangeTombstoneElision checks range tombstone elision and the
// reclaim of covered point keys.
func TestCompactRangeTombstoneElision(t *testing.T) {
	tomb := []RangeTombstone{{Start: "a", End: "z", Seq: 8}}
	points := []PointRecord{val("b", 5, "v5"), val("c", 9, "v9")}
	// Bottommost, no snapshots: tombstone and the covered key vanish.
	out, outT := Compact(points, tomb, nil, true)
	if len(outT) != 0 {
		t.Fatalf("bottommost: tombstone should be elided, got %+v", outT)
	}
	if got, want := keptSeqs(out), []uint64{9}; !reflect.DeepEqual(got, want) {
		t.Fatalf("bottommost: kept seqs = %v, want %v", got, want)
	}
	// Non-bottommost: tombstone survives and still reclaims the covered key.
	out, outT = Compact(points, tomb, nil, false)
	if len(outT) != 1 {
		t.Fatalf("non-bottommost: tombstone must survive, got %+v", outT)
	}
	if got, want := keptSeqs(out), []uint64{9}; !reflect.DeepEqual(got, want) {
		t.Fatalf("non-bottommost: kept seqs = %v, want %v", got, want)
	}
	// Snapshot at 6 observes the covered key: it must be retained.
	out, _ = Compact(points, tomb, []uint64{6}, true)
	if got, want := keptSeqs(out), []uint64{5, 9}; !reflect.DeepEqual(got, want) {
		t.Fatalf("snapshot protects covered key: kept seqs = %v, want %v", got, want)
	}
}

// TestCompactRangeTombstoneFragmentedOutput checks that surviving
// tombstones are re-emitted as non-overlapping fragments.
func TestCompactRangeTombstoneFragmentedOutput(t *testing.T) {
	tomb := []RangeTombstone{
		{Start: "a", End: "c", Seq: 10},
		{Start: "b", End: "d", Seq: 5},
	}
	_, outT := Compact(nil, tomb, nil, false)
	want := []RangeTombstone{
		{Start: "a", End: "b", Seq: 10},
		{Start: "b", End: "c", Seq: 10},
		{Start: "b", End: "c", Seq: 5},
		{Start: "c", End: "d", Seq: 5},
	}
	if !reflect.DeepEqual(outT, want) {
		t.Fatalf("fragmented output mismatch:\n got=%+v\nwant=%+v", outT, want)
	}
}

// TestCompactEquivalenceAcrossSnapshots compacts a three-level state twice
// and verifies identical visibility at every snapshot and the latest seq.
func TestCompactEquivalenceAcrossSnapshots(t *testing.T) {
	snapshots := []uint64{4, 9}
	latest := uint64(13)
	readSeqs := []uint64{4, 9, latest}
	l0a := Table{
		Points:     []PointRecord{val("a", 12, "a12"), del("b", 11), val("d", 7, "d7")},
		Tombstones: []RangeTombstone{{Start: "f", End: "j", Seq: 10}},
	}
	l0b := Table{
		Points: []PointRecord{val("c", 8, "c8"), val("g", 6, "g6")},
	}
	l1a := Table{
		Points:     []PointRecord{val("a", 8, "a8"), val("a", 2, "a2"), val("b", 5, "b5"), val("c", 3, "c3")},
		Tombstones: []RangeTombstone{{Start: "b", End: "d", Seq: 6}},
	}
	l1b := Table{
		Points: []PointRecord{val("e", 5, "e5"), val("f", 3, "f3")},
	}
	l2 := Table{
		Points: []PointRecord{val("a", 1, "a1"), val("e", 2, "e2"), val("f", 1, "f1"), val("k", 2, "k2")},
	}
	before := &DBState{Tables: []Table{l0a, l0b, l1a, l1b, l2}}
	// Round 1: compact L0 + overlapping L1 into L1 (L2 below, so not
	// bottommost).
	round1 := CompactTables([]Table{l0a, l0b, l1a, l1b}, snapshots, false)
	after1 := &DBState{Tables: []Table{round1, l2}}
	if err := VerifyEquivalence(before, after1, readSeqs); err != nil {
		t.Fatalf("round 1 (L0+L1 -> L1): %v", err)
	}
	// Round 2: compact the merged L1 with L2, bottommost.
	round2 := CompactTables([]Table{round1, l2}, snapshots, true)
	after2 := &DBState{Tables: []Table{round2}}
	if err := VerifyEquivalence(after1, after2, readSeqs); err != nil {
		t.Fatalf("round 2 (L1+L2 -> L2, bottommost): %v", err)
	}
	if err := VerifyEquivalence(before, after2, readSeqs); err != nil {
		t.Fatalf("end-to-end: %v", err)
	}
}

// TestCompactEquivalenceRandomized is a deterministic property test: a
// random multi-level state compacted fully into a single bottommost table
// must expose identical visibility at every snapshot and the latest seq.
func TestCompactEquivalenceRandomized(t *testing.T) {
	for seed := int64(0); seed < 50; seed++ {
		t.Run(fmt.Sprintf("seed=%d", seed), func(t *testing.T) {
			testCompactEquivalenceWithSeed(t, seed)
		})
	}
}

func testCompactEquivalenceWithSeed(t *testing.T, seed int64) {
	rng := rand.New(rand.NewSource(seed))
	keys := []string{"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l"}
	var tables []Table
	seq := uint64(0)
	nextSeq := func() uint64 { seq++; return seq }
	// Three levels, several tables each.
	for level := 0; level < 3; level++ {
		for n := 0; n < 3; n++ {
			var tb Table
			ops := 3 + rng.Intn(5)
			for i := 0; i < ops; i++ {
				s := nextSeq()
				switch rng.Intn(4) {
				case 0:
					tb.Points = append(tb.Points, del(keys[rng.Intn(len(keys))], s))
				case 1:
					a := keys[rng.Intn(len(keys))]
					b := keys[rng.Intn(len(keys))]
					if a > b {
						a, b = b, a
					}
					if a == b {
						b = b + "\x00"
					}
					tb.Tombstones = append(tb.Tombstones, RangeTombstone{Start: a, End: b, Seq: s})
				default:
					tb.Points = append(tb.Points, val(keys[rng.Intn(len(keys))], s, fmt.Sprintf("v%d", s)))
				}
			}
			tables = append(tables, tb)
		}
	}
	latest := seq
	snapshots := []uint64{latest / 4, latest / 2, 3 * latest / 4}
	readSeqs := append(append([]uint64{}, snapshots...), latest)
	before := &DBState{Tables: tables}
	merged := CompactTables(tables, snapshots, true)
	after := &DBState{Tables: []Table{merged}}
	if err := VerifyEquivalence(before, after, readSeqs); err != nil {
		t.Fatalf("randomized full compaction: %v", err)
	}
}
