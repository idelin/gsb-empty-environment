package tsdb

import (
	"math"
	"testing"
)

func mustBlock(t *testing.T, mint, maxt int64, ooo bool, lset Labels, samples []Sample) *Block {
	t.Helper()
	b := NewBlock(mint, maxt, ooo)
	if err := b.Add(lset, samples); err != nil {
		t.Fatalf("Add: %v", err)
	}
	return b
}

func TestMergePriorityDedup(t *testing.T) {
	mk := func() (Iterator, Iterator) {
		return NewListIterator([]Sample{{T: 1, V: 10}, {T: 2, V: 20}, {T: 4, V: 40}}),
			NewListIterator([]Sample{{T: 2, V: 99}, {T: 3, V: 30}, {T: 4, V: 44}})
	}
	a, b := mk()
	got, err := Collect(Merge(a, b))
	if err != nil {
		t.Fatal(err)
	}
	// First iterator wins on duplicate timestamps.
	assertSamplesEqual(t, []Sample{
		{T: 1, V: 10}, {T: 2, V: 20}, {T: 3, V: 30}, {T: 4, V: 40},
	}, got)

	a, b = mk()
	got, err = Collect(Merge(b, a))
	if err != nil {
		t.Fatal(err)
	}
	assertSamplesEqual(t, []Sample{
		{T: 1, V: 10}, {T: 2, V: 99}, {T: 3, V: 30}, {T: 4, V: 44},
	}, got)
}

func TestQueryOOOMergeTombstonesStale(t *testing.T) {
	lset := NewLabels(map[string]string{"__name__": "cpu"})
	ref := lset.Hash()
	stale := math.Float64frombits(StaleNaN)

	// In-order block: t=0..9, v=100+t, with a stale marker at t=5.
	var inOrder []Sample
	for ts := int64(0); ts < 10; ts++ {
		v := float64(100 + ts)
		if ts == 5 {
			v = stale
		}
		inOrder = append(inOrder, Sample{T: ts, V: v})
	}
	ordered := mustBlock(t, 0, 10, false, lset, inOrder)

	// OOO backfill: corrected values at t=2,4,6 and a new point t=15.
	ooo := mustBlock(t, 2, 16, true, lset, []Sample{
		{T: 2, V: 202}, {T: 4, V: 204}, {T: 6, V: 206}, {T: 15, V: 215},
	})

	// Overlapping tombstones: [3,4] + [4,5] merges to [3,5]; plus [7,8].
	tombs := Tombstones{{3, 4}, {4, 5}, {7, 8}}

	it := Query([]*Block{ooo, ordered}, ref, 1, 9, tombs)
	got, err := Collect(it)
	if err != nil {
		t.Fatal(err)
	}
	// Window [1,9]: t=3,4,5 tombstoned (5 also stale), t=7,8
	// tombstoned; t=2,4,6 prefer OOO values; t=4 tombstoned anyway.
	want := []Sample{
		{T: 1, V: 101},
		{T: 2, V: 202},
		{T: 6, V: 206},
		{T: 9, V: 109},
	}
	assertSamplesEqual(t, want, got)

	// Without tombstones, t=5 is still dropped (stale marker) and OOO
	// corrections win.
	got, err = Collect(Query([]*Block{ooo, ordered}, ref, 0, 15, nil))
	if err != nil {
		t.Fatal(err)
	}
	want = []Sample{
		{T: 0, V: 100}, {T: 1, V: 101}, {T: 2, V: 202}, {T: 3, V: 103},
		{T: 4, V: 204}, {T: 6, V: 206}, {T: 7, V: 107}, {T: 8, V: 108},
		{T: 9, V: 109}, {T: 15, V: 215},
	}
	assertSamplesEqual(t, want, got)
}

func TestQueryBoundsAndEmpty(t *testing.T) {
	lset := NewLabels(map[string]string{"__name__": "x"})
	ref := lset.Hash()
	b := mustBlock(t, 0, 100, false, lset, []Sample{
		{T: 10, V: 1}, {T: 50, V: 2}, {T: 90, V: 3},
	})
	got, err := Collect(Query([]*Block{b}, ref, 50, 50, nil))
	if err != nil {
		t.Fatal(err)
	}
	assertSamplesEqual(t, []Sample{{T: 50, V: 2}}, got)

	// No overlapping block.
	got, err = Collect(Query([]*Block{b}, ref, 100, 200, nil))
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 0 {
		t.Fatalf("expected no samples, got %v", got)
	}
	// Unknown series.
	got, err = Collect(Query([]*Block{b}, 12345, 0, 100, nil))
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 0 {
		t.Fatalf("expected no samples, got %v", got)
	}
}
