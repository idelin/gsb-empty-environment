package tsdb

import (
	"reflect"
	"sort"
	"testing"
)

func TestCompactAlignmentTombstonesAndConsistency(t *testing.T) {
	const window = int64(100)
	l1 := NewLabels(map[string]string{"__name__": "cpu", "host": "a"})
	l2 := NewLabels(map[string]string{"__name__": "mem", "host": "a"})
	ref1, ref2 := l1.Hash(), l2.Hash()
	// In-order block A: l1 t=0..250 step 10 (v=t), l2 t=5..245 step 10.
	blockA := NewBlock(0, 251, false)
	var s1, s2 []Sample
	for ts := int64(0); ts <= 250; ts += 10 {
		s1 = append(s1, Sample{T: ts, V: float64(ts)})
	}
	for ts := int64(5); ts <= 245; ts += 10 {
		s2 = append(s2, Sample{T: ts, V: float64(ts) * 2})
	}
	if err := blockA.Add(l1, s1); err != nil {
		t.Fatal(err)
	}
	if err := blockA.Add(l2, s2); err != nil {
		t.Fatal(err)
	}
	// OOO block B: corrected values for t=50 and t=120 of l1, plus a
	// new point t=55; corrections must win over block A.
	blockB := NewBlock(50, 121, true)
	if err := blockB.Add(l1, []Sample{
		{T: 50, V: 5000}, {T: 55, V: 5500}, {T: 120, V: 12000},
	}); err != nil {
		t.Fatal(err)
	}
	// Overlapping tombstones: [30,60]+[55,70] -> [30,70]; [200,220].
	tombs := Tombstones{{30, 60}, {55, 70}, {200, 220}}
	// Query results before compaction (OOO priority, tombstones
	// applied at query time).
	before1, err := Collect(Query([]*Block{blockB, blockA}, ref1, -1, 10000, tombs))
	if err != nil {
		t.Fatal(err)
	}
	before2, err := Collect(Query([]*Block{blockB, blockA}, ref2, -1, 10000, tombs))
	if err != nil {
		t.Fatal(err)
	}
	compacted, err := Compact(window, tombs, blockB, blockA)
	if err != nil {
		t.Fatal(err)
	}
	// Blocks must be aligned to [0,100), [100,200), [200,300).
	if len(compacted) != 3 {
		t.Fatalf("got %d compacted blocks, want 3", len(compacted))
	}
	for i, b := range compacted {
		wantLo := int64(i) * window
		if b.MinT != wantLo || b.MaxT != wantLo+window {
			t.Fatalf("block %d range = [%d, %d), want [%d, %d)",
				i, b.MinT, b.MaxT, wantLo, wantLo+window)
		}
		if b.OOO {
			t.Fatalf("block %d still marked OOO", i)
		}
	}
	// Query results after compaction must be identical without any
	// tombstones (deletion is now physical).
	after1, err := Collect(Query(compacted, ref1, -1, 10000, nil))
	if err != nil {
		t.Fatal(err)
	}
	after2, err := Collect(Query(compacted, ref2, -1, 10000, nil))
	if err != nil {
		t.Fatal(err)
	}
	assertSamplesEqual(t, before1, after1)
	assertSamplesEqual(t, before2, after2)
	// Spot-check: OOO corrections won, tombstoned ranges are gone.
	for _, s := range after1 {
		if s.T >= 30 && s.T <= 70 || s.T >= 200 && s.T <= 220 {
			t.Fatalf("tombstoned sample survived compaction: %+v", s)
		}
		if s.T == 120 && s.V != 12000 {
			t.Fatalf("t=120: v = %v, want 12000 (OOO priority)", s.V)
		}
	}
	// Inverted index is rebuilt on every compacted block.
	wantRefs := []uint64{ref1, ref2}
	sort.Slice(wantRefs, func(i, j int) bool { return wantRefs[i] < wantRefs[j] })
	for i, b := range compacted {
		got := b.Index().Match(Label{Name: "host", Value: "a"})
		if !reflect.DeepEqual(got, wantRefs) {
			t.Fatalf("block %d index Match(host=a) = %v, want %v", i, got, wantRefs)
		}
		if names := b.Index().LabelNames(); !reflect.DeepEqual(names, []string{"__name__", "host"}) {
			t.Fatalf("block %d LabelNames = %v", i, names)
		}
	}
	cpu := compacted[0].Index().Match(
		Label{Name: "host", Value: "a"},
		Label{Name: "__name__", Value: "cpu"},
	)
	if !reflect.DeepEqual(cpu, []uint64{ref1}) {
		t.Fatalf("multi-matcher Match = %v, want [%d]", cpu, ref1)
	}
}

func TestCompactEmptyAndNegativeTimestamps(t *testing.T) {
	// No blocks at all.
	out, err := Compact(100, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 0 {
		t.Fatalf("expected no blocks, got %d", len(out))
	}
	// Invalid window.
	if _, err := Compact(0, nil); err == nil {
		t.Fatal("expected error for non-positive window")
	}
	// Negative timestamps align to negative window boundaries.
	l := NewLabels(map[string]string{"__name__": "neg"})
	b := NewBlock(-250, -49, false)
	if err := b.Add(l, []Sample{
		{T: -250, V: 1}, {T: -150, V: 2}, {T: -50, V: 3},
	}); err != nil {
		t.Fatal(err)
	}
	out, err = Compact(100, nil, b)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 3 {
		t.Fatalf("got %d blocks, want 3", len(out))
	}
	wantRanges := [][2]int64{{-300, -200}, {-200, -100}, {-100, 0}}
	for i, blk := range out {
		if blk.MinT != wantRanges[i][0] || blk.MaxT != wantRanges[i][1] {
			t.Fatalf("block %d = [%d, %d), want [%d, %d)",
				i, blk.MinT, blk.MaxT, wantRanges[i][0], wantRanges[i][1])
		}
	}
	got, err := Collect(Query(out, l.Hash(), -1000, 0, nil))
	if err != nil {
		t.Fatal(err)
	}
	assertSamplesEqual(t, []Sample{
		{T: -250, V: 1}, {T: -150, V: 2}, {T: -50, V: 3},
	}, got)
}

func TestCompactFullyTombstonedSeries(t *testing.T) {
	l := NewLabels(map[string]string{"__name__": "gone"})
	b := NewBlock(0, 10, false)
	if err := b.Add(l, []Sample{{T: 1, V: 1}, {T: 2, V: 2}}); err != nil {
		t.Fatal(err)
	}
	out, err := Compact(100, Tombstones{{0, 10}}, b)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 0 {
		t.Fatalf("expected all samples deleted, got %d blocks", len(out))
	}
}
