package tsdb

import (
	"fmt"
	"sort"
)

// Compact merges the given blocks (in-order and OOO) per series,
// physically deletes all samples covered by the tombstones, and splits
// the result into new blocks aligned to fixed windows of the given
// size: every output block covers exactly [k*window, (k+1)*window).
//
// When the same timestamp exists in several input blocks, the sample
// from the block appearing first in the argument list wins; pass
// OOO/backfill blocks before in-order blocks to prefer corrected
// values. Each output block carries a freshly built inverted index.
func Compact(window int64, tombs Tombstones, blocks ...*Block) ([]*Block, error) {
	if window <= 0 {
		return nil, fmt.Errorf("tsdb: compaction window must be positive, got %d", window)
	}
	norm := tombs.Normalize()

	type seriesAcc struct {
		lset    Labels
		samples []Sample
	}
	merged := make(map[uint64]*seriesAcc)
	var order []uint64
	for _, b := range blocks {
		if b == nil {
			continue
		}
		for _, ref := range b.Refs() {
			bs := b.Series(ref)
			samples, err := Collect(bs.Chunk.Iterator())
			if err != nil {
				return nil, err
			}
			acc := merged[ref]
			if acc == nil {
				acc = &seriesAcc{lset: bs.Labels}
				merged[ref] = acc
				order = append(order, ref)
			}
			acc.samples = mergeSortedSamples(acc.samples, samples)
		}
	}

	type bucket struct {
		lset    Labels
		samples []Sample
	}
	buckets := make(map[int64]map[uint64]*bucket)
	var keys []int64
	for _, ref := range order {
		acc := merged[ref]
		samples := make([]Sample, 0, len(acc.samples))
		for _, s := range acc.samples {
			if norm.Covers(s.T) {
				continue // physical tombstone deletion
			}
			samples = append(samples, s)
		}
		for len(samples) > 0 {
			lo := floorDiv(samples[0].T, window) * window
			hi := lo + window
			cut := sort.Search(len(samples), func(i int) bool { return samples[i].T >= hi })
			bm := buckets[lo]
			if bm == nil {
				bm = make(map[uint64]*bucket)
				buckets[lo] = bm
				keys = append(keys, lo)
			}
			bm[ref] = &bucket{lset: acc.lset, samples: samples[:cut]}
			samples = samples[cut:]
		}
	}

	sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
	out := make([]*Block, 0, len(keys))
	for _, lo := range keys {
		b := NewBlock(lo, lo+window, false)
		bm := buckets[lo]
		refs := make([]uint64, 0, len(bm))
		for ref := range bm {
			refs = append(refs, ref)
		}
		sort.Slice(refs, func(i, j int) bool { return refs[i] < refs[j] })
		for _, ref := range refs {
			if err := b.Add(bm[ref].lset, bm[ref].samples); err != nil {
				return nil, err
			}
		}
		out = append(out, b)
	}
	return out, nil
}

// mergeSortedSamples merges two timestamp-sorted sample slices. On
// duplicate timestamps the sample from a (the higher-priority input)
// wins.
func mergeSortedSamples(a, b []Sample) []Sample {
	out := make([]Sample, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) && j < len(b) {
		switch {
		case a[i].T < b[j].T:
			out = append(out, a[i])
			i++
		case a[i].T > b[j].T:
			out = append(out, b[j])
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	out = append(out, a[i:]...)
	out = append(out, b[j:]...)
	return out
}

// floorDiv returns floor(t/m) for m > 0, also correct for negative t.
func floorDiv(t, m int64) int64 {
	q := t / m
	if t%m != 0 && t < 0 {
		q--
	}
	return q
}
