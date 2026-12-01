package xdsdelta

import (
	"sync"
	"time"
)

// Clock abstracts time so NACK backoff tests can advance a deterministic clock.
type Clock interface {
	Now() time.Time
}

// SystemClock uses the wall clock.
type SystemClock struct{}

// Now returns time.Now.
func (SystemClock) Now() time.Time { return time.Now() }

// FakeClock is a thread-safe manual clock for deterministic retry tests.
type FakeClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewFakeClock creates a fake clock at start.
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{now: start}
}

// Now returns the current fake time.
func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Advance moves the clock forward by d and returns the new time.
func (c *FakeClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
	return c.now
}

// Set replaces the fake time.
func (c *FakeClock) Set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = t
}

// BackoffPolicy controls exponential retry delay after repeated NACKs.
type BackoffPolicy struct {
	Initial time.Duration
	Max     time.Duration
	Factor  int
}

// DefaultBackoffPolicy returns a bounded exponential policy.
func DefaultBackoffPolicy() BackoffPolicy {
	return BackoffPolicy{
		Initial: 200 * time.Millisecond,
		Max:     30 * time.Second,
		Factor:  2,
	}
}

func (p BackoffPolicy) normalized() BackoffPolicy {
	if p.Initial <= 0 {
		p.Initial = 200 * time.Millisecond
	}
	if p.Max < p.Initial {
		p.Max = p.Initial
	}
	if p.Factor < 2 {
		p.Factor = 2
	}
	return p
}

// Delay returns the delay before the retry associated with failure attempt.
// attempt=1 uses Initial; attempt=2 uses Initial*Factor, and so on.
func (p BackoffPolicy) Delay(attempt int) time.Duration {
	p = p.normalized()
	if attempt <= 1 {
		return p.Initial
	}
	delay := p.Initial
	for current := 2; current <= attempt; current++ {
		if delay > p.Max/time.Duration(p.Factor) {
			return p.Max
		}
		delay *= time.Duration(p.Factor)
		if delay >= p.Max {
			return p.Max
		}
	}
	return delay
}
