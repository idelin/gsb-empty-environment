package exponentialhistogram

import "math"

// Quantile estimates the q-quantile, where q is in [0, 1]. It returns false
// for an empty histogram or an invalid q.
//
// Non-zero buckets are interpolated geometrically (uniformly in log space),
// which matches the exponential bucket geometry. Exact recorded minima and
// maxima are returned for q=0 and q=1. The zero bucket is represented by 0.
func (h *Histogram) Quantile(q float64) (float64, bool) {
	if h.count == 0 || math.IsNaN(q) || q < 0 || q > 1 {
		return 0, false
	}
	if q == 0 && h.hasValues {
		return h.min, true
	}
	if q == 1 && h.hasValues {
		return h.max, true
	}

	rank := q * float64(h.count)
	var cumulative uint64

	// Negative values are ordered from the largest magnitude (most negative)
	// to the smallest magnitude.
	for index := h.negative.end(); index >= h.negative.start && !h.negative.empty(); index-- {
		count := h.negative.at(index)
		if count == 0 {
			continue
		}
		if rank <= float64(cumulative+count) {
			fraction := (rank - float64(cumulative)) / float64(count)
			return h.clampQuantile(bucketQuantile(index, h.scale, fraction, true)), true
		}
		cumulative += count
	}

	if h.zeroCount > 0 {
		if rank <= float64(cumulative+h.zeroCount) {
			return 0, true
		}
		cumulative += h.zeroCount
	}

	for index := h.positive.start; index <= h.positive.end() && !h.positive.empty(); index++ {
		count := h.positive.at(index)
		if count == 0 {
			continue
		}
		if rank <= float64(cumulative+count) {
			fraction := (rank - float64(cumulative)) / float64(count)
			return h.clampQuantile(bucketQuantile(index, h.scale, fraction, false)), true
		}
		cumulative += count
	}

	if h.hasValues {
		return h.max, true
	}
	return 0, false
}

// Percentile estimates a percentile in [0, 100].
func (h *Histogram) Percentile(percentile float64) (float64, bool) {
	if math.IsNaN(percentile) || percentile < 0 || percentile > 100 {
		return 0, false
	}
	return h.Quantile(percentile / 100)
}

// P50 returns the median estimate.
func (h *Histogram) P50() (float64, bool) {
	return h.Quantile(0.50)
}

// P95 returns the 95th percentile estimate.
func (h *Histogram) P95() (float64, bool) {
	return h.Quantile(0.95)
}

// P99 returns the 99th percentile estimate.
func (h *Histogram) P99() (float64, bool) {
	return h.Quantile(0.99)
}

func bucketQuantile(index, scale int, fraction float64, negative bool) float64 {
	if fraction < 0 {
		fraction = 0
	} else if fraction > 1 {
		fraction = 1
	}

	width := math.Ldexp(1, -scale)
	exponent := math.Ldexp(float64(index), -scale)
	if negative {
		exponent += width * (1 - fraction)
		return -math.Exp2(exponent)
	}
	exponent += width * fraction
	return math.Exp2(exponent)
}

func (h *Histogram) clampQuantile(value float64) float64 {
	if !h.hasValues {
		return value
	}
	if value < h.min {
		return h.min
	}
	if value > h.max {
		return h.max
	}
	return value
}
