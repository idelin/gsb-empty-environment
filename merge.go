package exponentialhistogram

import (
	"fmt"
	"math"
)

// MergeAll merges every histogram in others into h.
func (h *Histogram) MergeAll(others ...*Histogram) error {
	for _, other := range others {
		if err := h.Merge(other); err != nil {
			return err
		}
	}
	return nil
}

// Merged returns a new histogram containing h and all others. The receiver is
// not modified.
func (h *Histogram) Merged(others ...*Histogram) (*Histogram, error) {
	result := h.Clone()
	if err := result.MergeAll(others...); err != nil {
		return nil, err
	}
	return result, nil
}

func mergeHistograms(a, b *Histogram) (*Histogram, error) {
	maxSize := a.maxSize
	if b.maxSize < maxSize {
		maxSize = b.maxSize
	}
	minScale := a.minScale
	if b.minScale < minScale {
		minScale = b.minScale
	}
	maxScale := a.maxScale
	if b.maxScale > maxScale {
		maxScale = b.maxScale
	}

	zeroThreshold := a.zeroThreshold
	if b.zeroThreshold > zeroThreshold {
		zeroThreshold = b.zeroThreshold
	}

	scale := a.scale
	if b.scale < scale {
		scale = b.scale
	}

	sources := [...]*Histogram{a, b}

	// Pick the highest scale that can hold the union in maxSize buckets per
	// side. This avoids allocating the enormous logical range that can appear
	// when two same-scale histograms have distant offsets.
	for {
		positiveMin, positiveMax, hasPositive := mergedRange(sources[:], scale, zeroThreshold, true)
		negativeMin, negativeMax, hasNegative := mergedRange(sources[:], scale, zeroThreshold, false)
		positiveSpan := 0
		if hasPositive {
			positiveSpan = positiveMax - positiveMin + 1
		}
		negativeSpan := 0
		if hasNegative {
			negativeSpan = negativeMax - negativeMin + 1
		}
		if positiveSpan <= maxSize && negativeSpan <= maxSize {
			break
		}
		if scale <= minScale {
			return nil, ErrMaxSizeExceeded
		}
		scale--
	}

	result := &Histogram{
		maxSize:       maxSize,
		maxScale:      maxScale,
		minScale:      minScale,
		scale:         scale,
		zeroThreshold: zeroThreshold,
		zeroCount:     a.zeroCount + b.zeroCount,
		count:         a.count + b.count,
		sum:           a.sum + b.sum,
	}

	for _, source := range sources {
		source.positive.forEach(func(index int, count uint64) {
			if zeroThreshold > 0 && UpperBoundary(index, source.scale) <= zeroThreshold {
				result.zeroCount += count
				return
			}
			result.positive.add(shiftBucketIndex(index, source.scale, scale), count)
		})
		source.negative.forEach(func(index int, count uint64) {
			if zeroThreshold > 0 && UpperBoundary(index, source.scale) <= zeroThreshold {
				result.zeroCount += count
				return
			}
			result.negative.add(shiftBucketIndex(index, source.scale, scale), count)
		})
	}

	combinedCount := result.zeroCount + result.positive.total() + result.negative.total()
	if combinedCount != result.count {
		return nil, fmt.Errorf("%w: merged=%d, expected=%d", ErrCountMismatch, combinedCount, result.count)
	}

	switch {
	case a.hasValues && b.hasValues:
		result.min = math.Min(a.min, b.min)
		result.max = math.Max(a.max, b.max)
		result.hasValues = true
	case a.hasValues:
		result.min, result.max, result.hasValues = a.min, a.max, true
	case b.hasValues:
		result.min, result.max, result.hasValues = b.min, b.max, true
	}

	return result, nil
}

// mergedRange returns the union range after reducing each source to target
// scale and dropping buckets whose inclusive upper bound fits the merged zero
// threshold.
func mergedRange(sources []*Histogram, targetScale int, zeroThreshold float64, positive bool) (int, int, bool) {
	var minimum, maximum int
	found := false
	for _, source := range sources {
		ring := &source.negative
		if positive {
			ring = &source.positive
		}
		if ring.empty() {
			continue
		}
		for index := ring.start; index <= ring.end(); index++ {
			if ring.at(index) == 0 {
				continue
			}
			if zeroThreshold > 0 && UpperBoundary(index, source.scale) <= zeroThreshold {
				continue
			}
			targetIndex := shiftBucketIndex(index, source.scale, targetScale)
			if !found {
				minimum, maximum, found = targetIndex, targetIndex, true
			} else {
				if targetIndex < minimum {
					minimum = targetIndex
				}
				if targetIndex > maximum {
					maximum = targetIndex
				}
			}
		}
	}
	return minimum, maximum, found
}

func shiftBucketIndex(index, sourceScale, targetScale int) int {
	if sourceScale <= targetScale {
		return index
	}
	return floorDivPow2(index, uint(sourceScale-targetScale))
}
