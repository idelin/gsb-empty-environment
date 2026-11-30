package lsm

import "sort"

// stripeOf returns the index of the snapshot stripe containing seq.
//
// Snapshots (sorted ascending) partition the sequence-number space into
// len(snapshots)+1 stripes: stripe 0 holds seqs <= snapshots[0], stripe i
// holds seqs in (snapshots[i-1], snapshots[i]], and the last stripe holds
// seqs above the newest snapshot. All readers (snapshots and the latest
// state) observe the same newest record within a stripe, so older records
// of the same user key in the same stripe are invisible and droppable.
func stripeOf(snapshots []uint64, seq uint64) int {
	return sort.Search(len(snapshots), func(i int) bool { return snapshots[i] >= seq })
}

// snapshotInRange reports whether any snapshot s satisfies lo <= s < hi.
func snapshotInRange(snapshots []uint64, lo, hi uint64) bool {
	i := sort.Search(len(snapshots), func(i int) bool { return snapshots[i] >= lo })
	return i < len(snapshots) && snapshots[i] < hi
}

// Compact merges point records and range tombstones from the input
// SSTables of a single compaction into the records that must be written to
// the target level, honoring snapshot visibility.
//
// snapshots is the sorted list of active snapshot sequence numbers (may be
// empty). bottommost must be true only if the target level is the deepest
// level that may contain these keys, i.e. no file in any lower level
// overlaps the compacted key range; only then may deletion and range
// tombstones from the oldest stripe be elided.
//
// The returned point records are sorted by (key asc, seq desc); the
// returned tombstones are fragmented, non-overlapping, and ordered.
func Compact(input []PointRecord, tombstones []RangeTombstone, snapshots []uint64, bottommost bool) (out []PointRecord, outTombstones []RangeTombstone) {
	if !sort.SliceIsSorted(snapshots, func(i, j int) bool { return snapshots[i] < snapshots[j] }) {
		panic("lsm: snapshots must be sorted ascending")
	}
	frags := FragmentTombstones(tombstones)

	sorted := make([]PointRecord, len(input))
	copy(sorted, input)
	sort.Slice(sorted, func(i, j int) bool {
		if sorted[i].Key != sorted[j].Key {
			return sorted[i].Key < sorted[j].Key
		}
		return sorted[i].Seq > sorted[j].Seq
	})

	for i := 0; i < len(sorted); {
		j := i
		for j < len(sorted) && sorted[j].Key == sorted[i].Key {
			j++
		}
		out = compactKeyGroup(out, sorted[i:j], frags, snapshots, bottommost)
		i = j
	}

	// Elide range tombstones only in the oldest stripe at the bottommost
	// level; otherwise re-emit them fragmented.
	for _, frag := range frags {
		for _, seq := range frag.SeqNums {
			if bottommost && stripeOf(snapshots, seq) == 0 {
				continue
			}
			outTombstones = append(outTombstones, RangeTombstone{Start: frag.Start, End: frag.End, Seq: seq})
		}
	}
	return out, outTombstones
}

// compactKeyGroup applies the retention rules to all versions of a single
// user key, ordered by seq descending.
func compactKeyGroup(out, versions []PointRecord, frags []Fragment, snapshots []uint64, bottommost bool) []PointRecord {
	lastStripe := -1
	for _, v := range versions {
		// Range-tombstone coverage: a version shadowed by a tombstone t
		// (t.Seq > v.Seq) is droppable when no snapshot in [v.Seq, t.Seq)
		// can still observe it. The tombstone either survives in the
		// output (shadowing lower levels) or is itself elided at the
		// bottommost level, in which case the version must go as well.
		if tseq, ok := minCoveringSeqGreaterThan(frags, v.Key, v.Seq); ok {
			if !snapshotInRange(snapshots, v.Seq, tseq) {
				continue
			}
		}
		stripe := stripeOf(snapshots, v.Seq)
		if stripe == lastStripe {
			// Older version within the same stripe: invisible to every
			// snapshot and to the latest state.
			continue
		}
		lastStripe = stripe
		if v.Kind == KindDelete && stripe == 0 && bottommost {
			// Point deletion tombstone in the oldest stripe with no
			// lower level left to shadow: elide it together with all
			// (already dropped) older versions.
			continue
		}
		out = append(out, v)
	}
	return out
}

// CompactTables is a convenience driver: it merges the point records and
// range tombstones of the given input tables and returns the output table
// for the target level.
func CompactTables(inputs []Table, snapshots []uint64, bottommost bool) Table {
	var points []PointRecord
	var tombstones []RangeTombstone
	for _, t := range inputs {
		points = append(points, t.Points...)
		tombstones = append(tombstones, t.Tombstones...)
	}
	out, outT := Compact(points, tombstones, snapshots, bottommost)
	return Table{Points: out, Tombstones: outT}
}
