// Package leaparray implements a Sentinel-style LeapArray: a fixed-size ring
// of time-aligned metric buckets (a sliding window made of fixed-length
// slices). Every bucket slot is reset atomically when it is reused for a new
// window, and all counters are atomic, so concurrent readers and writers never
// observe data races or stale values left over from a previous period.
package leaparray

import "sync/atomic"

// MetricBucket holds the per-window counters. All fields use atomic storage so
// that many goroutines can update the same bucket concurrently without a lock.
type MetricBucket struct {
	pass      atomic.Int64
	block     atomic.Int64
	success   atomic.Int64
	error     atomic.Int64
	slow      atomic.Int64
	rtSumMs   atomic.Int64
	maxRtMs   atomic.Int64
	minRtMs   atomic.Int64
	rtSamples atomic.Int64
}

// Reset zeroes every counter in the bucket using atomic stores.
func (b *MetricBucket) reset() {
	b.pass.Store(0)
	b.block.Store(0)
	b.success.Store(0)
	b.error.Store(0)
	b.slow.Store(0)
	b.rtSumMs.Store(0)
	b.maxRtMs.Store(0)
	b.minRtMs.Store(0)
	b.rtSamples.Store(0)
}

// Add merges another bucket's current values into b.
func (b *MetricBucket) add(other *MetricBucket) {
	b.pass.Add(other.pass.Load())
	b.block.Add(other.block.Load())
	b.success.Add(other.success.Load())
	b.error.Add(other.error.Load())
	b.slow.Add(other.slow.Load())
	b.rtSumMs.Add(other.rtSumMs.Load())
	b.rtSamples.Add(other.rtSamples.Load())
	if v := other.maxRtMs.Load(); v > b.maxRtMs.Load() {
		b.maxRtMs.Store(v)
	}
	if v := other.minRtMs.Load(); v != 0 && (b.minRtMs.Load() == 0 || v < b.minRtMs.Load()) {
		b.minRtMs.Store(v)
	}
}

func (b *MetricBucket) recordRT(rtMs int64) {
	if rtMs < 0 {
		rtMs = 0
	}
	b.rtSumMs.Add(rtMs)
	b.rtSamples.Add(1)
	for {
		max := b.maxRtMs.Load()
		if rtMs <= max || b.maxRtMs.CompareAndSwap(max, rtMs) {
			break
		}
	}
	for {
		min := b.minRtMs.Load()
		if (min != 0 && rtMs >= min) || b.minRtMs.CompareAndSwap(min, rtMs) {
			break
		}
	}
}

// Pass returns the number of requests admitted in the window.
func (b *MetricBucket) Pass() int64 { return b.pass.Load() }

// Block returns the number of requests rejected in the window.
func (b *MetricBucket) Block() int64 { return b.block.Load() }

// Success returns the number of successful completed calls.
func (b *MetricBucket) Success() int64 { return b.success.Load() }

// Error returns the number of failed completed calls.
func (b *MetricBucket) Error() int64 { return b.error.Load() }

// Slow returns the number of completed calls whose latency exceeded the
// configured threshold.
func (b *MetricBucket) Slow() int64 { return b.slow.Load() }

// RTSumMs returns the sum of recorded response times in milliseconds.
func (b *MetricBucket) RTSumMs() int64 { return b.rtSumMs.Load() }

// RTSamples returns the number of recorded response-time samples.
func (b *MetricBucket) RTSamples() int64 { return b.rtSamples.Load() }

// MaxRtMs returns the maximum response time seen, or 0 when no samples exist.
func (b *MetricBucket) MaxRtMs() int64 { return b.maxRtMs.Load() }

// MinRtMs returns the minimum response time seen, or 0 when no samples exist.
func (b *MetricBucket) MinRtMs() int64 { return b.minRtMs.Load() }

// WindowWrap pairs a bucket with the aligned start timestamp of the window it
// represents. windowStart is mutated only under the per-slot reset protocol
// when the slot is claimed for a new window.
type WindowWrap struct {
	windowStart atomic.Int64
	bucket      MetricBucket
}

// WindowStart returns the aligned millisecond timestamp at which this window
// begins.
func (w *WindowWrap) WindowStart() int64 { return w.windowStart.Load() }

// Bucket returns the metric bucket attached to this window.
func (w *WindowWrap) Bucket() *MetricBucket { return &w.bucket }
