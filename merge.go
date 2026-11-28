package tsdb

// Merge returns an iterator that performs a k-way merge over the given
// iterators, which must each produce samples in increasing timestamp
// order. When several iterators hold a sample at the same timestamp,
// the sample from the iterator appearing first in the argument list
// wins (priority order); the duplicates are dropped.
func Merge(iters ...Iterator) Iterator {
	filtered := make([]Iterator, 0, len(iters))
	for _, it := range iters {
		if it != nil {
			filtered = append(filtered, it)
		}
	}
	return &mergeIterator{
		iters: filtered,
		ts:    make([]int64, len(filtered)),
		vs:    make([]float64, len(filtered)),
		ok:    make([]bool, len(filtered)),
	}
}

type mergeIterator struct {
	iters  []Iterator
	ts     []int64
	vs     []float64
	ok     []bool
	primed bool
	lastT  int64
	curT   int64
	curV   float64
	err    error
}

func (m *mergeIterator) advance(i int) {
	if m.iters[i].Next() {
		m.ts[i], m.vs[i] = m.iters[i].At()
		m.ok[i] = true
		return
	}
	m.ok[i] = false
	if err := m.iters[i].Err(); err != nil && m.err == nil {
		m.err = err
	}
}

func (m *mergeIterator) Next() bool {
	if m.err != nil {
		return false
	}
	if !m.primed {
		for i := range m.iters {
			m.advance(i)
		}
		m.primed = true
	} else {
		// Consume all heads sitting at the previously emitted
		// timestamp (deduplication).
		for i := range m.iters {
			if m.ok[i] && m.ts[i] == m.lastT {
				m.advance(i)
			}
		}
	}
	if m.err != nil {
		return false
	}
	best := -1
	for i := range m.iters {
		if !m.ok[i] {
			continue
		}
		if best == -1 || m.ts[i] < m.ts[best] {
			best = i
		}
	}
	if best == -1 {
		return false
	}
	m.lastT = m.ts[best]
	m.curT, m.curV = m.ts[best], m.vs[best]
	return true
}

func (m *mergeIterator) At() (int64, float64) { return m.curT, m.curV }

func (m *mergeIterator) Err() error { return m.err }

// filterIterator drops samples for which keep returns false.
type filterIterator struct {
	it   Iterator
	keep func(t int64, v float64) bool
}

func (f *filterIterator) Next() bool {
	for f.it.Next() {
		t, v := f.it.At()
		if f.keep(t, v) {
			return true
		}
	}
	return false
}

func (f *filterIterator) At() (int64, float64) { return f.it.At() }

func (f *filterIterator) Err() error { return f.it.Err() }

// FilterTombstones returns an iterator that skips all samples whose
// timestamp falls inside any (closed) tombstone interval.
func FilterTombstones(it Iterator, tombs Tombstones) Iterator {
	norm := tombs.Normalize()
	if len(norm) == 0 {
		return it
	}
	return &filterIterator{it: it, keep: func(t int64, _ float64) bool {
		return !norm.Covers(t)
	}}
}

// SkipStale returns an iterator that drops samples carrying the
// Prometheus stale marker (StaleNaN).
func SkipStale(it Iterator) Iterator {
	return &filterIterator{it: it, keep: func(_ int64, v float64) bool {
		return !IsStaleNaN(v)
	}}
}

// Bounded returns an iterator restricted to the closed interval
// [mint, maxt].
func Bounded(it Iterator, mint, maxt int64) Iterator {
	return &filterIterator{it: it, keep: func(t int64, _ float64) bool {
		return t >= mint && t <= maxt
	}}
}

// NewQueryIterator composes the standard query pipeline: k-way merge
// of the given chunk iterators (argument order defines duplicate
// priority), tombstone filtering, stale-marker removal, and bounding
// to the closed interval [mint, maxt].
func NewQueryIterator(mint, maxt int64, tombs Tombstones, iters ...Iterator) Iterator {
	return Bounded(SkipStale(FilterTombstones(Merge(iters...), tombs)), mint, maxt)
}

// Query returns an iterator over the samples of the series with the
// given reference across all blocks overlapping [mint, maxt]. Blocks
// earlier in the slice win on duplicate timestamps, so OOO/backfill
// blocks should be passed before in-order blocks when corrected values
// are preferred. Tombstoned and stale samples are filtered out.
func Query(blocks []*Block, ref uint64, mint, maxt int64, tombs Tombstones) Iterator {
	var iters []Iterator
	for _, b := range blocks {
		if b == nil || !b.Overlaps(mint, maxt) {
			continue
		}
		if bs := b.Series(ref); bs != nil {
			iters = append(iters, bs.Chunk.Iterator())
		}
	}
	return NewQueryIterator(mint, maxt, tombs, iters...)
}
