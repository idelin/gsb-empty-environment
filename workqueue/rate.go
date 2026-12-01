package workqueue

import (
	"math"
	"sync"
	"time"
)

// RateLimiter computes the delay before a key may be enqueued again.
type RateLimiter[K comparable] interface {
	When(key K) time.Duration
	Forget(key K)
}

// ExponentialBackoff is a per-key exponential failure backoff. The first
// failure uses BaseDelay; subsequent calls multiply the previous delay by
// Factor until MaxDelay is reached. Forget clears the key's failure count.
type ExponentialBackoff[K comparable] struct {
	mu       sync.Mutex
	base     time.Duration
	factor   float64
	max      time.Duration
	failures map[K]int
}

func NewExponentialBackoff[K comparable](base, max time.Duration, factor float64) *ExponentialBackoff[K] {
	if base <= 0 {
		base = 10 * time.Millisecond
	}
	if max < base {
		max = base
	}
	if factor <= 1 {
		factor = 2
	}
	return &ExponentialBackoff[K]{
		base:     base,
		factor:   factor,
		max:      max,
		failures: make(map[K]int),
	}
}

func (b *ExponentialBackoff[K]) When(key K) time.Duration {
	b.mu.Lock()
	defer b.mu.Unlock()

	failureCount := b.failures[key]
	b.failures[key] = failureCount + 1

	delay := b.base
	for attempt := 0; attempt < failureCount; attempt++ {
		next := time.Duration(math.Round(float64(delay) * b.factor))
		if next <= 0 || next < delay {
			return b.max
		}
		delay = next
		if delay >= b.max {
			return b.max
		}
	}
	if delay > b.max {
		return b.max
	}
	return delay
}

func (b *ExponentialBackoff[K]) Forget(key K) {
	b.mu.Lock()
	defer b.mu.Unlock()
	delete(b.failures, key)
}

func (b *ExponentialBackoff[K]) FailureCount(key K) int {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.failures[key]
}

// TokenBucket is a deterministic-injectable global token bucket. It reserves
// one token immediately and returns the delay until that reservation can be
// satisfied.
type TokenBucket struct {
	mu     sync.Mutex
	clock  Clock
	qps    float64
	burst  float64
	tokens float64
	last   time.Time
}

func NewTokenBucket(clock Clock, qps float64, burst int) *TokenBucket {
	if clock == nil {
		clock = SystemClock{}
	}
	if qps <= 0 {
		qps = 1
	}
	if burst <= 0 {
		burst = 1
	}
	return &TokenBucket{
		clock:  clock,
		qps:    qps,
		burst:  float64(burst),
		tokens: float64(burst),
	}
}

func (b *TokenBucket) ReserveDelay() time.Duration {
	b.mu.Lock()
	defer b.mu.Unlock()

	now := b.clock.Now()
	if b.last.IsZero() {
		b.last = now
	}
	if elapsed := now.Sub(b.last).Seconds(); elapsed > 0 {
		b.tokens = math.Min(b.burst, b.tokens+elapsed*b.qps)
		b.last = now
	}

	if b.tokens >= 1 {
		b.tokens--
		return 0
	}

	needed := 1 - b.tokens
	delay := time.Duration(math.Ceil((needed / b.qps) * float64(time.Second)))
	if delay < 0 {
		delay = 0
	}
	b.tokens--
	return delay
}

// CombinedRateLimiter applies per-key exponential backoff and a global token
// bucket. The returned delay is the maximum of the two.
type CombinedRateLimiter[K comparable] struct {
	backoff *ExponentialBackoff[K]
	bucket  *TokenBucket
}

func NewCombinedRateLimiter[K comparable](backoff *ExponentialBackoff[K], bucket *TokenBucket) *CombinedRateLimiter[K] {
	return &CombinedRateLimiter[K]{backoff: backoff, bucket: bucket}
}

func (r *CombinedRateLimiter[K]) When(key K) time.Duration {
	backoffDelay := r.backoff.When(key)
	bucketDelay := time.Duration(0)
	if r.bucket != nil {
		bucketDelay = r.bucket.ReserveDelay()
	}
	if backoffDelay >= bucketDelay {
		return backoffDelay
	}
	return bucketDelay
}

func (r *CombinedRateLimiter[K]) Forget(key K) {
	r.backoff.Forget(key)
}
