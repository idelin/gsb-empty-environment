package cassandra

import (
	"bytes"
	"hash/fnv"
	"sort"
)

// Cell is a single column value (or a tombstone) with its LWW timestamp,
// expressed in coordinator-assigned microseconds.
type Cell struct {
	// Timestamp is the Cassandra style write timestamp. Higher always wins.
	Timestamp int64
	// IsTombstone marks a deletion. On an exact timestamp tie a tombstone
	// wins over a live write.
	IsTombstone bool
	// Value is the raw column bytes. It is ignored for tombstones but is
	// still part of the deterministic tie-break between equal live writes.
	Value []byte
}

// clone returns an independent copy of the cell.
func (c Cell) clone() Cell {
	if c.Value == nil {
		return Cell{Timestamp: c.Timestamp, IsTombstone: c.IsTombstone}
	}
	value := make([]byte, len(c.Value))
	copy(value, c.Value)
	return Cell{Timestamp: c.Timestamp, IsTombstone: c.IsTombstone, Value: value}
}

// compareCells implements the strict Cassandra style ordering
// (timestamp, isTombstone, value):
//
//  1. the larger timestamp wins;
//  2. on equal timestamps a tombstone wins over a live write;
//  3. on equal timestamps and equal kind, the lexicographically larger
//     value wins.
//
// It returns a negative number when a loses, zero on an exact tie and a
// positive number when a wins.
func compareCells(a, b Cell) int {
	switch {
	case a.Timestamp > b.Timestamp:
		return 1
	case a.Timestamp < b.Timestamp:
		return -1
	}
	if a.IsTombstone != b.IsTombstone {
		if a.IsTombstone {
			return 1
		}
		return -1
	}
	return bytes.Compare(a.Value, b.Value)
}

// WinningCell returns the cell that survives a Last-Write-Wins merge of the
// two candidates using compareCells. On an exact tie either input is
// identical so the first is returned.
func WinningCell(a, b Cell) Cell {
	if compareCells(a, b) >= 0 {
		return a
	}
	return b
}

// Row maps a column name to its current winning cell. A tombstone remains in
// the map until gc_grace_seconds elapses so that it can shadow stale writes.
type Row map[string]Cell

// Clone returns a deep copy of the row.
func (r Row) Clone() Row {
	out := make(Row, len(r))
	for column, cell := range r {
		out[column] = cell.clone()
	}
	return out
}

// MergeRow folds other into base using the deterministic LWW tie-break and
// returns the merged row. Neither input is mutated.
func MergeRow(base, other Row) Row {
	merged := base.Clone()
	for column, incoming := range other {
		current, ok := merged[column]
		if !ok || compareCells(incoming, current) > 0 {
			merged[column] = incoming.clone()
		}
	}
	return merged
}

// Mutation is a column-level write applied to one row on one replica.
type Mutation struct {
	Key   string
	Cells map[string]Cell
}

// Clone returns a deep copy of the mutation.
func (m Mutation) Clone() Mutation {
	cells := make(map[string]Cell, len(m.Cells))
	for column, cell := range m.Cells {
		cells[column] = cell.clone()
	}
	return Mutation{Key: m.Key, Cells: cells}
}

// Apply merges the mutation into the row using LWW semantics and reports
// whether at least one column changed. Applying the same mutation twice is
// idempotent: the second application reports no change.
func (m Mutation) Apply(row Row) (changed bool) {
	for column, incoming := range m.Cells {
		current, ok := row[column]
		if !ok || compareCells(incoming, current) > 0 {
			row[column] = incoming.clone()
			changed = true
		}
	}
	return changed
}

// DiffMutation builds the minimal repair mutation needed to bring target up
// to the merged row: only columns that target is missing or that lose the
// LWW comparison against merged are included.
func DiffMutation(key string, merged, target Row) Mutation {
	patch := Mutation{Key: key, Cells: make(map[string]Cell)}
	for column, winner := range merged {
		current, ok := target[column]
		if !ok || compareCells(winner, current) > 0 {
			patch.Cells[column] = winner.clone()
		}
	}
	return patch
}

// SizeBytes is the simulated on-wire size of the mutation used by the hinted
// handoff byte quota.
func (m Mutation) SizeBytes() int {
	size := len(m.Key)
	for column, cell := range m.Cells {
		size += len(column) + 8 + 1 + len(cell.Value)
	}
	return size
}

// Digest returns a deterministic FNV-1a 64 bit digest of the row contents.
// Columns are serialized in sorted order so equal logical rows always hash to
// the same digest even though Go map iteration is randomized.
func (r Row) Digest() uint64 {
	hasher := fnv.New64a()
	columns := make([]string, 0, len(r))
	for column := range r {
		columns = append(columns, column)
	}
	sort.Strings(columns)
	for _, column := range columns {
		cell := r[column]
		hasher.Write([]byte(column))
		hasher.Write([]byte{0})
		var timestamp [8]byte
		v := uint64(cell.Timestamp)
		for i := 7; i >= 0; i-- {
			timestamp[i] = byte(v)
			v >>= 8
		}
		hasher.Write(timestamp[:])
		if cell.IsTombstone {
			hasher.Write([]byte{1})
		} else {
			hasher.Write([]byte{0})
			hasher.Write(cell.Value)
		}
		hasher.Write([]byte{0})
	}
	return hasher.Sum64()
}
