package tsdb

// Sample is a single timestamped value. Timestamps are milliseconds
// since the Unix epoch.
type Sample struct {
	T int64
	V float64
}

// Iterator iterates over samples in increasing timestamp order.
type Iterator interface {
	// Next advances the iterator. It returns false when the iterator
	// is exhausted or an error occurred (check Err).
	Next() bool
	// At returns the current sample. It is only valid after a
	// successful Next call.
	At() (t int64, v float64)
	// Err returns the first error encountered during iteration.
	Err() error
}

// NewListIterator returns an iterator over the given samples, which
// must be sorted by timestamp.
func NewListIterator(samples []Sample) Iterator {
	return &listIterator{samples: samples}
}

type listIterator struct {
	samples []Sample
	idx     int
}

func (it *listIterator) Next() bool {
	if it.idx >= len(it.samples) {
		return false
	}
	it.idx++
	return true
}

func (it *listIterator) At() (int64, float64) {
	s := it.samples[it.idx-1]
	return s.T, s.V
}

func (it *listIterator) Err() error { return nil }

// Collect drains an iterator into a slice of samples.
func Collect(it Iterator) ([]Sample, error) {
	var out []Sample
	for it.Next() {
		t, v := it.At()
		out = append(out, Sample{T: t, V: v})
	}
	return out, it.Err()
}
