package tsdb

import "sort"

// Interval is a closed time interval [MinT, MaxT]: both bounds are
// inclusive, matching Prometheus tombstone semantics.
type Interval struct {
	MinT int64
	MaxT int64
}

// Tombstones is a set of deleted time intervals.
type Tombstones []Interval

// Normalize sorts the intervals and merges all overlapping closed
// intervals (intervals sharing a boundary point, e.g. [1,5] and [5,9],
// are merged into [1,9]). The input is not modified.
func (ts Tombstones) Normalize() Tombstones {
	if len(ts) == 0 {
		return nil
	}
	sorted := make(Tombstones, len(ts))
	copy(sorted, ts)
	sort.Slice(sorted, func(i, j int) bool {
		if sorted[i].MinT != sorted[j].MinT {
			return sorted[i].MinT < sorted[j].MinT
		}
		return sorted[i].MaxT < sorted[j].MaxT
	})
	out := sorted[:1]
	for _, iv := range sorted[1:] {
		last := &out[len(out)-1]
		if iv.MinT <= last.MaxT {
			if iv.MaxT > last.MaxT {
				last.MaxT = iv.MaxT
			}
			continue
		}
		out = append(out, iv)
	}
	return out
}

// Add inserts a new closed interval and returns the normalized set.
func (ts Tombstones) Add(mint, maxt int64) Tombstones {
	return append(ts, Interval{MinT: mint, MaxT: maxt}).Normalize()
}

// Covers reports whether t falls inside any interval. The tombstones
// must be normalized (see Normalize).
func (ts Tombstones) Covers(t int64) bool {
	i := sort.Search(len(ts), func(i int) bool { return ts[i].MinT > t }) - 1
	return i >= 0 && t <= ts[i].MaxT
}
