package tsdb

import (
	"errors"
	"fmt"
	"sort"
)

// ErrOutOfOrder is returned when an out-of-order sample is older than
// the current out_of_order_time_window allows.
var ErrOutOfOrder = errors.New("tsdb: out of order sample beyond the out-of-order time window")

// OOOHead buffers out-of-order samples that cannot be appended to the
// in-order XOR head chunk. Samples are kept sorted per series; a sample
// arriving for an already-buffered timestamp overwrites the previous
// value (last write wins).
//
// The acceptance window is dynamic: a sample with timestamp t is
// accepted iff t >= maxTime-window, where maxTime is the highest
// timestamp observed so far (either inserted here or reported via
// Observe from the in-order head).
type OOOHead struct {
	window  int64
	maxTime int64
	hasMax  bool
	series  map[uint64]*oooSeries
}

type oooSeries struct {
	lset    Labels
	samples []Sample // sorted by T, unique timestamps
}

// NewOOOHead creates an OOO buffer accepting samples up to window
// milliseconds behind the current maximum timestamp.
func NewOOOHead(window int64) *OOOHead {
	return &OOOHead{
		window: window,
		series: make(map[uint64]*oooSeries),
	}
}

// Observe advances the maximum timestamp seen by the in-order head,
// which tightens the OOO acceptance window.
func (h *OOOHead) Observe(t int64) {
	if !h.hasMax || t > h.maxTime {
		h.maxTime = t
		h.hasMax = true
	}
}

// MaxTime returns the highest timestamp observed so far.
func (h *OOOHead) MaxTime() (int64, bool) { return h.maxTime, h.hasMax }

// MinValidTime returns the lowest timestamp still accepted by Insert.
func (h *OOOHead) MinValidTime() (int64, bool) {
	if !h.hasMax {
		return 0, false
	}
	return h.maxTime - h.window, true
}

// Insert buffers an out-of-order sample. It returns ErrOutOfOrder if t
// is below the current window boundary. A sample with a timestamp that
// is already buffered overwrites the previous value.
func (h *OOOHead) Insert(lset Labels, t int64, v float64) error {
	if h.hasMax && t < h.maxTime-h.window {
		return fmt.Errorf("%w: t=%d below min valid time %d",
			ErrOutOfOrder, t, h.maxTime-h.window)
	}
	ref := lset.Hash()
	s := h.series[ref]
	if s == nil {
		s = &oooSeries{lset: lset}
		h.series[ref] = s
	}
	i := sort.Search(len(s.samples), func(i int) bool { return s.samples[i].T >= t })
	if i < len(s.samples) && s.samples[i].T == t {
		s.samples[i].V = v
	} else {
		s.samples = append(s.samples, Sample{})
		copy(s.samples[i+1:], s.samples[i:])
		s.samples[i] = Sample{T: t, V: v}
	}
	h.Observe(t)
	return nil
}

// Samples returns the buffered samples of a series, sorted by
// timestamp.
func (h *OOOHead) Samples(ref uint64) []Sample {
	s := h.series[ref]
	if s == nil {
		return nil
	}
	out := make([]Sample, len(s.samples))
	copy(out, s.samples)
	return out
}

// Refs returns the sorted references of all buffered series.
func (h *OOOHead) Refs() []uint64 {
	refs := make([]uint64, 0, len(h.series))
	for ref := range h.series {
		refs = append(refs, ref)
	}
	sort.Slice(refs, func(i, j int) bool { return refs[i] < refs[j] })
	return refs
}

// Flush converts the buffered samples into an OOO block. It returns
// nil when the buffer is empty. The buffer is reset afterwards.
func (h *OOOHead) Flush() *Block {
	if len(h.series) == 0 {
		return nil
	}
	var minT, maxT int64
	first := true
	for _, s := range h.series {
		if len(s.samples) == 0 {
			continue
		}
		lo, hi := s.samples[0].T, s.samples[len(s.samples)-1].T
		if first || lo < minT {
			minT = lo
		}
		if first || hi > maxT {
			maxT = hi
		}
		first = false
	}
	if first {
		return nil
	}
	b := NewBlock(minT, maxT+1, true)
	for _, ref := range h.Refs() {
		s := h.series[ref]
		if len(s.samples) == 0 {
			continue
		}
		// Cannot fail: refs are unique and samples are sorted.
		_ = b.Add(s.lset, s.samples)
	}
	h.series = make(map[uint64]*oooSeries)
	return b
}
