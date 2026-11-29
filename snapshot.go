package exponentialhistogram

import (
	"fmt"
	"math"
)

// Snapshot is a transport-friendly, detached representation of an
// exponential histogram. Positive and negative Counts use the same scale and
// describe absolute magnitudes.
type Snapshot struct {
	Scale         int
	ZeroThreshold float64
	ZeroCount     uint64
	Positive      Buckets
	Negative      Buckets
	Count         uint64
	Sum           float64
	Min           float64
	Max           float64
	HasMinMax     bool
}

// Snapshot returns a detached copy suitable for cross-process aggregation.
func (h *Histogram) Snapshot() Snapshot {
	return Snapshot{
		Scale:         h.scale,
		ZeroThreshold: h.zeroThreshold,
		ZeroCount:     h.zeroCount,
		Positive:      bucketsOf(&h.positive),
		Negative:      bucketsOf(&h.negative),
		Count:         h.count,
		Sum:           h.sum,
		Min:           h.min,
		Max:           h.max,
		HasMinMax:     h.hasValues,
	}
}

// FromSnapshot reconstructs a histogram and downsamples it if the imported
// bucket ranges exceed cfg.MaxSize. A zero Snapshot.Count is treated as
// unknown and derived from the bucket data; a non-zero mismatching Count is an
// error.
func FromSnapshot(snapshot Snapshot, cfg Config) (*Histogram, error) {
	cfg = cfg.withDefaults()
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	if snapshot.Scale < MinMappingScale || snapshot.Scale > MaxMappingScale {
		return nil, fmt.Errorf("%w: snapshot scale %d", ErrInvalidScale, snapshot.Scale)
	}
	if snapshot.ZeroThreshold < 0 || math.IsNaN(snapshot.ZeroThreshold) || math.IsInf(snapshot.ZeroThreshold, 0) {
		return nil, fmt.Errorf("%w: snapshot zero threshold", ErrInvalidConfig)
	}

	positiveMin, positiveMax, hasPositive := bucketRange(snapshot.Positive)
	negativeMin, negativeMax, hasNegative := bucketRange(snapshot.Negative)
	scale := snapshot.Scale
	for {
		shift := uint(scale - snapshot.Scale)
		positiveSpan := 0
		if hasPositive {
			positiveSpan = floorDivPow2(positiveMax, shift) - floorDivPow2(positiveMin, shift) + 1
		}
		negativeSpan := 0
		if hasNegative {
			negativeSpan = floorDivPow2(negativeMax, shift) - floorDivPow2(negativeMin, shift) + 1
		}
		if positiveSpan <= cfg.MaxSize && negativeSpan <= cfg.MaxSize {
			break
		}
		if scale <= cfg.MinScale {
			return nil, ErrMaxSizeExceeded
		}
		scale--
	}

	result := &Histogram{
		maxSize:       cfg.MaxSize,
		maxScale:      cfg.MaxScale,
		minScale:      cfg.MinScale,
		scale:         scale,
		zeroThreshold: snapshot.ZeroThreshold,
		zeroCount:     snapshot.ZeroCount,
		sum:           snapshot.Sum,
		min:           snapshot.Min,
		max:           snapshot.Max,
		hasValues:     snapshot.HasMinMax,
	}

	addSnapshotBuckets(&result.positive, snapshot.Positive, snapshot.Scale, scale)
	addSnapshotBuckets(&result.negative, snapshot.Negative, snapshot.Scale, scale)
	result.count = result.zeroCount + result.positive.total() + result.negative.total()

	if snapshot.Count != 0 && snapshot.Count != result.count {
		return nil, fmt.Errorf("%w: imported=%d, bucket total=%d", ErrCountMismatch, snapshot.Count, result.count)
	}
	if result.hasValues && (math.IsNaN(result.min) || math.IsNaN(result.max) || result.min > result.max) {
		return nil, fmt.Errorf("%w: invalid min/max", ErrInvalidConfig)
	}
	return result, nil
}

func bucketRange(buckets Buckets) (int, int, bool) {
	var minimum, maximum int
	found := false
	for i, count := range buckets.Counts {
		if count == 0 {
			continue
		}
		index := buckets.Offset + i
		if !found {
			minimum, maximum, found = index, index, true
		} else {
			if index < minimum {
				minimum = index
			}
			if index > maximum {
				maximum = index
			}
		}
	}
	return minimum, maximum, found
}

func addSnapshotBuckets(ring *bucketRing, buckets Buckets, sourceScale, targetScale int) {
	for i, count := range buckets.Counts {
		if count == 0 {
			continue
		}
		ring.add(shiftBucketIndex(buckets.Offset+i, sourceScale, targetScale), count)
	}
}
