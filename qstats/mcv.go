package qstats

import "sort"

// MCVEntry is one most-frequent-value entry with its exact sample count.
type MCVEntry struct {
	// Value is the representative scalar observed in the stream.
	Value any
	// Count is the exact number of stream rows carrying this value.
	Count int64
}

// MCV is the ordered list of most frequent values of a column. Entries are
// sorted by descending count (ties by canonical key) so the list is
// deterministic.
type MCV struct {
	// Entries are the retained high-frequency values.
	Entries []MCVEntry
	// Limit is the configured maximum number of entries.
	Limit int
	// Mass is the sum of Counts over Entries (exact rows covered by the MCV).
	Mass int64

	index map[string]int
}

type mcvRaw struct {
	key   string
	value any
	count int64
}

// buildMCV selects the top-limit frequent values from an exact frequency map.
func buildMCV(counts map[string]int64, reps map[string]any, limit int) *MCV {
	if limit <= 0 {
		limit = DefaultMCVSize
	}
	raw := make([]mcvRaw, 0, len(counts))
	for key, count := range counts {
		raw = append(raw, mcvRaw{key: key, value: reps[key], count: count})
	}
	sort.Slice(raw, func(i, j int) bool {
		if raw[i].count != raw[j].count {
			return raw[i].count > raw[j].count
		}
		return raw[i].key < raw[j].key
	})

	kept := limit
	if kept > len(raw) {
		kept = len(raw)
	}
	m := &MCV{Limit: limit, index: make(map[string]int, kept)}
	for i := 0; i < kept; i++ {
		m.Entries = append(m.Entries, MCVEntry{Value: raw[i].value, Count: raw[i].count})
		m.Mass += raw[i].count
		m.index[raw[i].key] = i
	}
	return m
}

// find returns the MCV index of v. It first tries the canonical key and then
// falls back to cross-type value equality so numeric literals of different
// Go widths still hit the exact entry.
func (m *MCV) find(v any) (int, bool) {
	if m == nil {
		return -1, false
	}
	if i, ok := m.index[canonKey(v)]; ok {
		return i, true
	}
	for i := range m.Entries {
		if valuesEqual(m.Entries[i].Value, v) {
			return i, true
		}
	}
	return -1, false
}

// Contains reports whether v is an MCV value.
func (m *MCV) Contains(v any) bool {
	_, ok := m.find(v)
	return ok
}

// Lookup returns the exact MCV entry for v when present.
func (m *MCV) Lookup(v any) (MCVEntry, bool) {
	i, ok := m.find(v)
	if !ok {
		return MCVEntry{}, false
	}
	return m.Entries[i], true
}
