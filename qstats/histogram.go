package qstats

import "sort"

// Default histogram and MCV sizing constants.
const (
	// DefaultMCVSize is the default number of single-column MCV entries.
	DefaultMCVSize = 128
	// DefaultJointMCVSize is the default number of joint MCV combinations.
	DefaultJointMCVSize = 256
	// DefaultHistBuckets is the default target equi-depth bucket count.
	DefaultHistBuckets = 32
	// DefaultHLLPrecision is the default HyperLogLog precision (2^14 registers).
	DefaultHLLPrecision = 14
	// DefaultCorrDecayLambda controls how fast independence weight decays
	// with functional dependency degree: w_ind = exp(-lambda * d).
	DefaultCorrDecayLambda = 3.0
)

// Range is a single ordered-domain interval with optional, optionally open
// bounds. A missing bound means unbounded on that side.
type Range struct {
	Lo     any
	Hi     any
	HasLo  bool
	HasHi  bool
	LoOpen bool
	HiOpen bool
}

// Contains reports whether v lies inside the range using exact ordering.
func (r Range) Contains(v any) bool {
	if v == nil {
		return false
	}
	if r.HasLo {
		c := compareValues(v, r.Lo)
		if c < 0 || (c == 0 && r.LoOpen) {
			return false
		}
	}
	if r.HasHi {
		c := compareValues(v, r.Hi)
		if c > 0 || (c == 0 && r.HiOpen) {
			return false
		}
	}
	return true
}

// IntersectRanges intersects a conjunction of ranges. The second return
// value is false when the intersection is empty.
func IntersectRanges(rs []Range) (Range, bool) {
	cur := Range{}
	for _, r := range rs {
		if !cur.HasLo {
			cur.Lo, cur.HasLo, cur.LoOpen = r.Lo, r.HasLo, r.LoOpen
		} else if r.HasLo {
			c := compareValues(r.Lo, cur.Lo)
			switch {
			case c > 0:
				cur.Lo, cur.LoOpen = r.Lo, r.LoOpen
			case c == 0:
				cur.LoOpen = cur.LoOpen || r.LoOpen
			}
		}
		if !cur.HasHi {
			cur.Hi, cur.HasHi, cur.HiOpen = r.Hi, r.HasHi, r.HiOpen
		} else if r.HasHi {
			c := compareValues(r.Hi, cur.Hi)
			switch {
			case c < 0:
				cur.Hi, cur.HiOpen = r.Hi, r.HiOpen
			case c == 0:
				cur.HiOpen = cur.HiOpen || r.HiOpen
			}
		}
		if cur.HasLo && cur.HasHi {
			c := compareValues(cur.Lo, cur.Hi)
			if c > 0 || (c == 0 && (cur.LoOpen || cur.HiOpen)) {
				return Range{}, false
			}
		}
	}
	return cur, true
}

// Bucket is one equi-depth histogram bucket over non-MCV values.
type Bucket struct {
	// Lo is the smallest distinct value in the bucket (inclusive).
	Lo any
	// Hi is the largest distinct value in the bucket (inclusive).
	Hi any
	// Count is the total number of stream rows in this bucket.
	Count int64
	// NDV is the number of distinct (non-MCV) values in the bucket.
	NDV int64
	// LoCount is the exact frequency of Lo.
	LoCount int64
	// HiCount is the exact frequency of Hi.
	HiCount int64
}

// Histogram is an equi-depth histogram built over the values left after
// removing MCV entries and NULLs. Buckets are contiguous and ordered.
type Histogram struct {
	Buckets          []Bucket
	Total            int64
	RequestedBuckets int
	Kind             ValueKind
}

// buildHistogram constructs equi-depth buckets from sorted distinct keys and
// their exact frequencies. Each distinct value stays whole in one bucket;
// bucket depths target total/requested and boundaries fall at quantile keys.
func buildHistogram(keys []any, counts []int64, kind ValueKind, requested int) *Histogram {
	if requested <= 0 {
		requested = DefaultHistBuckets
	}
	h := &Histogram{RequestedBuckets: requested, Kind: kind}
	if len(keys) == 0 {
		return h
	}

	total := int64(0)
	for _, c := range counts {
		total += c
	}
	h.Total = total

	bucketTarget := requested
	if bucketTarget > len(keys) {
		bucketTarget = len(keys)
	}
	depth := float64(total) / float64(bucketTarget)

	var cur *Bucket
	curIndex := -1
	before := int64(0)
	for i, key := range keys {
		idx := int(float64(before) / depth)
		if idx >= bucketTarget {
			idx = bucketTarget - 1
		}
		if idx != curIndex {
			h.Buckets = append(h.Buckets, Bucket{Lo: key, LoCount: counts[i]})
			cur = &h.Buckets[len(h.Buckets)-1]
			curIndex = idx
		}
		cur.Hi = key
		cur.HiCount = counts[i]
		cur.Count += counts[i]
		cur.NDV++
		before += counts[i]
	}
	return h
}

// sortedNonMCVKeys returns the sorted non-MCV distinct values with counts.
func sortedNonMCVKeys(counts map[string]int64, reps map[string]any, mcv *MCV) ([]any, []int64, ValueKind) {
	type item struct {
		key   string
		value any
		count int64
	}
	items := make([]item, 0, len(counts))
	for key, count := range counts {
		if mcv != nil && mcv.index != nil {
			if _, ok := mcv.index[key]; ok {
				continue
			}
		}
		items = append(items, item{key: key, value: reps[key], count: count})
	}
	sort.Slice(items, func(i, j int) bool {
		c := compareValues(items[i].value, items[j].value)
		if c != 0 {
			return c < 0
		}
		return items[i].key < items[j].key
	})
	keys := make([]any, len(items))
	cnts := make([]int64, len(items))
	kind := KindUnknown
	for i, it := range items {
		keys[i] = it.value
		cnts[i] = it.count
		if kind == KindUnknown {
			kind = KindOf(it.value)
		}
	}
	return keys, cnts, kind
}

// bucketFor returns the bucket whose closed domain contains x.
func (h *Histogram) bucketFor(x any) *Bucket {
	for i := range h.Buckets {
		b := &h.Buckets[i]
		if compareValues(x, b.Lo) >= 0 && compareValues(x, b.Hi) <= 0 {
			return b
		}
	}
	return nil
}

// pointCount estimates the number of rows at a single non-MCV value using the
// bucket's uniform distinct-value density. MCV values contribute zero here:
// their exact counts are added by the MCV path (MCV exact-hit deduction).
func (h *Histogram) pointCount(x any, mcv *MCV) float64 {
	if h == nil || h.Total == 0 || x == nil {
		return 0
	}
	if mcv != nil && mcv.Contains(x) {
		return 0
	}
	b := h.bucketFor(x)
	if b == nil || b.NDV == 0 {
		return 0
	}
	return float64(b.Count) / float64(b.NDV)
}

// intervalCount estimates the row count inside an interval by summing each
// overlapping bucket's contribution. Fully covered buckets contribute their
// exact depth; partially covered buckets use linear interpolation across
// the bucket domain.
func (h *Histogram) intervalCount(iv Range) float64 {
	if h == nil || h.Total == 0 {
		return 0
	}
	var count float64
	for i := range h.Buckets {
		count += h.Buckets[i].intervalCount(iv)
	}
	return count
}

// intervalFraction returns intervalCount divided by histogram total.
func (h *Histogram) intervalFraction(iv Range) float64 {
	if h == nil || h.Total == 0 {
		return 0
	}
	return clamp01(h.intervalCount(iv) / float64(h.Total))
}

// intervalCount is the per-bucket linear-interpolation estimator.
func (b *Bucket) intervalCount(iv Range) float64 {
	if iv.HasLo {
		c := compareValues(b.Hi, iv.Lo)
		if c < 0 || (c == 0 && iv.LoOpen) {
			return 0
		}
	}
	if iv.HasHi {
		c := compareValues(b.Lo, iv.Hi)
		if c > 0 || (c == 0 && iv.HiOpen) {
			return 0
		}
	}

	fullyLow := !iv.HasLo ||
		compareValues(b.Lo, iv.Lo) > 0 ||
		(compareValues(b.Lo, iv.Lo) == 0 && !iv.LoOpen)
	fullyHigh := !iv.HasHi ||
		compareValues(b.Hi, iv.Hi) < 0 ||
		(compareValues(b.Hi, iv.Hi) == 0 && !iv.HiOpen)
	if fullyLow && fullyHigh {
		return float64(b.Count)
	}

	ol, oh := b.Lo, b.Hi
	if iv.HasLo && compareValues(iv.Lo, ol) > 0 {
		ol = iv.Lo
	}
	if iv.HasHi && compareValues(iv.Hi, oh) < 0 {
		oh = iv.Hi
	}
	span := domainDistance(b.Lo, b.Hi)
	if span <= 0 {
		return float64(b.Count)
	}
	frac := clamp01(domainDistance(ol, oh) / span)
	if frac <= 0 {
		// Zero-width closed overlap (e.g. BETWEEN x AND x): fall back to the
		// bucket's uniform per-distinct-value density, matching equality.
		if b.NDV > 0 {
			return float64(b.Count) / float64(b.NDV)
		}
		return 0
	}
	return float64(b.Count) * frac
}
