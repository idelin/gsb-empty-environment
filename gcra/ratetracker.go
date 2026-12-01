package gcra

import (
	"sync"
	"time"
)

// RateTracker is a small fixed-window bucket estimator used to adapt lease
// batch sizes to recent node consumption.
type RateTracker struct {
	mu          sync.Mutex
	windowNanos int64
	bucketNanos int64
	buckets     []int64
	lastBucket  int64
	initialized bool
}

// NewRateTracker creates a tracker with bucketCount buckets covering window.
func NewRateTracker(window time.Duration, bucketCount int) *RateTracker {
	if window <= 0 {
		window = time.Second
	}
	if bucketCount <= 0 {
		bucketCount = 10
	}
	bucketNanos := int64(window) / int64(bucketCount)
	if bucketNanos <= 0 {
		bucketNanos = 1
	}
	return &RateTracker{
		windowNanos: bucketNanos * int64(bucketCount),
		bucketNanos: bucketNanos,
		buckets:     make([]int64, bucketCount),
	}
}

// Observe records consumed tokens at now.
func (r *RateTracker) Observe(tokens int64, now time.Time) {
	if tokens <= 0 {
		return
	}
	nowNanos := now.UnixNano()

	r.mu.Lock()
	defer r.mu.Unlock()
	index := nowNanos / r.bucketNanos
	r.advanceLocked(index)
	r.buckets[index%int64(len(r.buckets))] += tokens
}

// TokensPerSecond returns the summed fixed-window rate, rounded down.
func (r *RateTracker) TokensPerSecond(now time.Time) int64 {
	nowNanos := now.UnixNano()

	r.mu.Lock()
	defer r.mu.Unlock()
	index := nowNanos / r.bucketNanos
	r.advanceLocked(index)

	var total int64
	for _, tokens := range r.buckets {
		total += tokens
	}
	if r.windowNanos <= 0 {
		return 0
	}
	return total * int64(time.Second) / r.windowNanos
}

func (r *RateTracker) advanceLocked(currentIndex int64) {
	if !r.initialized {
		r.lastBucket = currentIndex
		r.initialized = true
		return
	}
	if currentIndex == r.lastBucket {
		return
	}
	if currentIndex < r.lastBucket {
		clear(r.buckets)
		r.lastBucket = currentIndex
		return
	}

	delta := currentIndex - r.lastBucket
	bucketCount := int64(len(r.buckets))
	if delta >= bucketCount {
		clear(r.buckets)
	} else {
		for step := int64(1); step <= delta; step++ {
			r.buckets[(r.lastBucket+step)%bucketCount] = 0
		}
	}
	r.lastBucket = currentIndex
}
