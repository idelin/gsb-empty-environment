package tailsampling

import "time"

// tokenBucket is a lazy-refill token bucket evaluated against an injected
// clock. Refill happens on demand, so there is no background timer.
type tokenBucket struct {
	rate       float64 // tokens added per second
	burst      float64 // maximum token balance
	tokens     float64
	lastRefill time.Time
}

func newTokenBucket(rate float64, now time.Time) *tokenBucket {
	return &tokenBucket{
		rate:       rate,
		burst:      rate,
		tokens:     rate,
		lastRefill: now,
	}
}

func (b *tokenBucket) refill(now time.Time) {
	if b.rate <= 0 || !now.After(b.lastRefill) {
		return
	}
	if b.lastRefill.IsZero() {
		b.lastRefill = now
		return
	}
	elapsed := now.Sub(b.lastRefill).Seconds()
	b.tokens += elapsed * b.rate
	// Tolerate float drift so allocations such as 10*0.6 cannot refill one
	// token above the intended integer burst capacity.
	if b.tokens > b.burst && b.tokens-b.burst > 1e-9 {
		b.tokens = b.burst
	}
	b.lastRefill = now
}

// tryTake consumes one token when the bucket is non-empty.
func (b *tokenBucket) tryTake(now time.Time) bool {
	b.refill(now)
	if b.tokens < 1 {
		return false
	}
	b.tokens--
	return true
}

// available exposes the post-refill balance for diagnostics and tests.
func (b *tokenBucket) available(now time.Time) float64 {
	b.refill(now)
	return b.tokens
}
