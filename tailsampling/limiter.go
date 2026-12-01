package tailsampling

import (
	"math"
	"sync"
	"time"
)

// TokenBucket is a thread-safe token-bucket rate limiter with an injectable
// clock. Tokens accrue at RatePerSecond up to Burst; each granted trace
// consumes exactly one token, so accounting is conserved.
type TokenBucket struct {
	mu       sync.Mutex
	clock    Clock
	rate     float64
	burst    float64
	tokens   float64
	last     time.Time
	started  bool
	granted  int64
	denied   int64
	consumed float64
	accrued  float64
}

// NewTokenBucket creates a bucket with the given refill rate (tokens/second)
// and burst capacity. A non-positive burst defaults to the rate. A nil clock
// uses RealClock.
func NewTokenBucket(ratePerSecond, burst float64, clock Clock) *TokenBucket {
	if ratePerSecond < 0 {
		ratePerSecond = 0
	}
	if burst <= 0 {
		burst = ratePerSecond
	}
	if clock == nil {
		clock = RealClock{}
	}
	return &TokenBucket{
		clock:  clock,
		rate:   ratePerSecond,
		burst:  burst,
		tokens: burst,
	}
}

// Rate returns the configured refill rate in tokens per second.
func (b *TokenBucket) Rate() float64 { return b.rate }

// Burst returns the configured maximum token balance.
func (b *TokenBucket) Burst() float64 { return b.burst }

func (b *TokenBucket) refillLocked(now time.Time) {
	if !b.started {
		b.started = true
		b.last = now
		b.tokens = b.burst
		return
	}
	if now.Before(b.last) {
		// Clock moved backwards (e.g. fake clock reset): re-anchor without
		// awarding negative elapsed time.
		b.last = now
		return
	}
	elapsed := now.Sub(b.last).Seconds()
	if elapsed <= 0 {
		return
	}
	added := elapsed * b.rate
	b.accrued += added
	b.tokens = math.Min(b.burst, b.tokens+added)
	b.last = now
}

// Allow consumes one token at now. It returns false when the bucket is empty.
func (b *TokenBucket) Allow(now time.Time) bool { return b.AllowN(now, 1) }

// AllowN consumes n tokens at now. Negative n is treated as a no-op grant.
func (b *TokenBucket) AllowN(now time.Time, n float64) bool {
	if n <= 0 {
		return true
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	b.refillLocked(now)
	if b.tokens+1e-12 >= n {
		b.tokens -= n
		b.consumed += n
		b.granted++
		return true
	}
	b.denied++
	return false
}

// Available returns the current token balance after refilling to now.
func (b *TokenBucket) Available(now time.Time) float64 {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.refillLocked(now)
	return b.tokens
}

// Counters returns the number of granted and denied attempts and the total
// number of consumed tokens.
func (b *TokenBucket) Counters() (granted, denied int64, consumed float64) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.granted, b.denied, b.consumed
}

// Accrued returns the gross token amount added by time-based refill. Together
// with Available and Counters it supports token-conservation assertions.
func (b *TokenBucket) Accrued() float64 {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.accrued
}
