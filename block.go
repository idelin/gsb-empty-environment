package tsdb

import (
	"errors"
	"sort"
)

// Block is an immutable set of series chunks covering the half-open
// time range [MinT, MaxT). Blocks produced by Compact have MinT/MaxT
// aligned to the compaction window.
type Block struct {
	MinT int64 // inclusive
	MaxT int64 // exclusive
	OOO  bool  // true if the block originates from the OOO head

	series map[uint64]*BlockSeries
	refs   []uint64
	index  *InvertedIndex
}

// BlockSeries is a single series inside a block.
type BlockSeries struct {
	Ref    uint64
	Labels Labels
	Chunk  *XORChunk
}

// NewBlock creates an empty block covering [mint, maxt).
func NewBlock(mint, maxt int64, ooo bool) *Block {
	return &Block{
		MinT:   mint,
		MaxT:   maxt,
		OOO:    ooo,
		series: make(map[uint64]*BlockSeries),
		index:  NewInvertedIndex(),
	}
}

// Add inserts a series into the block. Samples are sorted by timestamp
// and duplicate timestamps are resolved with last-write-wins before
// encoding. It returns an error if the series already exists or no
// samples are given.
func (b *Block) Add(lset Labels, samples []Sample) error {
	if len(samples) == 0 {
		return errors.New("tsdb: cannot add a series without samples")
	}
	ref := lset.Hash()
	if _, ok := b.series[ref]; ok {
		return errors.New("tsdb: series already exists in block")
	}
	sorted := make([]Sample, len(samples))
	copy(sorted, samples)
	sort.SliceStable(sorted, func(i, j int) bool { return sorted[i].T < sorted[j].T })
	deduped := sorted[:0]
	for i, s := range sorted {
		if i+1 < len(sorted) && sorted[i+1].T == s.T {
			continue // keep the last write for this timestamp
		}
		deduped = append(deduped, s)
	}
	chk := NewXORChunk()
	app, err := chk.Appender()
	if err != nil {
		return err
	}
	for _, s := range deduped {
		app.Append(s.T, s.V)
	}
	b.series[ref] = &BlockSeries{Ref: ref, Labels: lset, Chunk: chk}
	b.refs = append(b.refs, ref)
	b.index.Add(ref, lset)
	return nil
}

// Series returns the series with the given reference, or nil.
func (b *Block) Series(ref uint64) *BlockSeries { return b.series[ref] }

// Refs returns the references of all series in the block.
func (b *Block) Refs() []uint64 {
	out := make([]uint64, len(b.refs))
	copy(out, b.refs)
	return out
}

// Index returns the block's inverted index.
func (b *Block) Index() *InvertedIndex { return b.index }

// Overlaps reports whether the block's range intersects the closed
// query interval [mint, maxt].
func (b *Block) Overlaps(mint, maxt int64) bool {
	return b.MinT <= maxt && b.MaxT > mint
}

// InvertedIndex maps label name/value pairs to sorted series
// references.
type InvertedIndex struct {
	postings map[string]map[string][]uint64
}

// NewInvertedIndex creates an empty index.
func NewInvertedIndex() *InvertedIndex {
	return &InvertedIndex{postings: make(map[string]map[string][]uint64)}
}

// Add adds a series to the index.
func (ix *InvertedIndex) Add(ref uint64, lset Labels) {
	for _, l := range lset {
		values, ok := ix.postings[l.Name]
		if !ok {
			values = make(map[string][]uint64)
			ix.postings[l.Name] = values
		}
		values[l.Value] = insertRef(values[l.Value], ref)
	}
}

func insertRef(refs []uint64, ref uint64) []uint64 {
	i := sort.Search(len(refs), func(i int) bool { return refs[i] >= ref })
	if i < len(refs) && refs[i] == ref {
		return refs
	}
	refs = append(refs, 0)
	copy(refs[i+1:], refs[i:])
	refs[i] = ref
	return refs
}

// Postings returns the sorted series references for a name/value pair.
func (ix *InvertedIndex) Postings(name, value string) []uint64 {
	values, ok := ix.postings[name]
	if !ok {
		return nil
	}
	refs := values[value]
	out := make([]uint64, len(refs))
	copy(out, refs)
	return out
}

// Match returns the sorted series references matching all given labels.
func (ix *InvertedIndex) Match(matchers ...Label) []uint64 {
	if len(matchers) == 0 {
		return nil
	}
	result := ix.Postings(matchers[0].Name, matchers[0].Value)
	for _, m := range matchers[1:] {
		result = intersectRefs(result, ix.Postings(m.Name, m.Value))
	}
	return result
}

func intersectRefs(a, b []uint64) []uint64 {
	var out []uint64
	i, j := 0, 0
	for i < len(a) && j < len(b) {
		switch {
		case a[i] < b[j]:
			i++
		case a[i] > b[j]:
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	return out
}

// LabelNames returns the sorted label names present in the index.
func (ix *InvertedIndex) LabelNames() []string {
	names := make([]string, 0, len(ix.postings))
	for name := range ix.postings {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// LabelValues returns the sorted values for a label name.
func (ix *InvertedIndex) LabelValues(name string) []string {
	values := ix.postings[name]
	out := make([]string, 0, len(values))
	for v := range values {
		out = append(out, v)
	}
	sort.Strings(out)
	return out
}
