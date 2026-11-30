package lsm

import "sort"

// Fragment is a non-overlapping key range [Start, End) together with the
// sequence numbers of every range tombstone covering it, sorted in
// descending order.
type Fragment struct {
	Start   string
	End     string
	SeqNums []uint64 // descending
}

// Covers reports whether the fragment contains key.
func (f Fragment) Covers(key string) bool {
	return f.Start <= key && key < f.End
}

// VisibleAt returns the sequence numbers of the fragment visible at readSeq
// (i.e. those with seq <= readSeq), in descending order.
func (f Fragment) VisibleAt(readSeq uint64) []uint64 {
	i := sort.Search(len(f.SeqNums), func(i int) bool { return f.SeqNums[i] <= readSeq })
	return f.SeqNums[i:]
}

// Fragmenter incrementally collects range tombstones and splits them into
// strictly non-overlapping, ordered fragments on sequence-number
// boundaries.
type Fragmenter struct {
	tombstones []RangeTombstone
}

// Add registers a tombstone [start, end)@seq. start must be < end.
func (f *Fragmenter) Add(start, end string, seq uint64) {
	if start >= end {
		panic("lsm: invalid range tombstone bounds")
	}
	f.tombstones = append(f.tombstones, RangeTombstone{Start: start, End: end, Seq: seq})
}

// Finish fragments all added tombstones and returns the ordered,
// non-overlapping fragments. Key intervals covered by no tombstone are
// omitted.
func (f *Fragmenter) Finish() []Fragment {
	return FragmentTombstones(f.tombstones)
}

// FragmentTombstones splits an arbitrary set of possibly overlapping
// tombstones into ordered, non-overlapping fragments.
func FragmentTombstones(tombstones []RangeTombstone) []Fragment {
	if len(tombstones) == 0 {
		return nil
	}
	bounds := make([]string, 0, 2*len(tombstones))
	for _, t := range tombstones {
		bounds = append(bounds, t.Start, t.End)
	}
	sort.Strings(bounds)
	uniq := bounds[:1]
	for _, b := range bounds[1:] {
		if b != uniq[len(uniq)-1] {
			uniq = append(uniq, b)
		}
	}
	var frags []Fragment
	for i := 0; i+1 < len(uniq); i++ {
		lo, hi := uniq[i], uniq[i+1]
		var seqs []uint64
		for _, t := range tombstones {
			if t.Start <= lo && t.End >= hi {
				seqs = append(seqs, t.Seq)
			}
		}
		if len(seqs) == 0 {
			continue
		}
		sort.Slice(seqs, func(a, b int) bool { return seqs[a] > seqs[b] })
		frags = append(frags, Fragment{Start: lo, End: hi, SeqNums: seqs})
	}
	return frags
}

// findFragment returns the index of the fragment containing key, or -1.
// It runs in O(log K) where K is the number of fragments.
func findFragment(frags []Fragment, key string) int {
	i := sort.Search(len(frags), func(i int) bool { return frags[i].End > key })
	if i < len(frags) && frags[i].Start <= key {
		return i
	}
	return -1
}

// Covered reports whether key is deleted at readSeq by any of the
// fragments, i.e. whether a covering tombstone with seq <= readSeq exists.
// It runs in O(log K + log S) where S is the per-fragment tombstone count.
func Covered(frags []Fragment, key string, readSeq uint64) bool {
	i := findFragment(frags, key)
	if i < 0 {
		return false
	}
	seqs := frags[i].SeqNums
	j := sort.Search(len(seqs), func(j int) bool { return seqs[j] <= readSeq })
	return j < len(seqs)
}

// minCoveringSeqGreaterThan returns the smallest tombstone sequence number
// covering key that is strictly greater than seq. This is the tombstone that
// shadows a version with the given seq at the highest read sequences.
func minCoveringSeqGreaterThan(frags []Fragment, key string, seq uint64) (uint64, bool) {
	i := findFragment(frags, key)
	if i < 0 {
		return 0, false
	}
	seqs := frags[i].SeqNums // descending
	// Find the last (smallest) element still > seq.
	j := sort.Search(len(seqs), func(j int) bool { return seqs[j] <= seq })
	if j == 0 {
		return 0, false
	}
	return seqs[j-1], true
}
