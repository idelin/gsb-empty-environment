package rsocket

import "sync"

// Clock returns an absolute monotone-ish time in milliseconds. The zero value
// is valid as long as the same clock is used consistently.
type Clock func() int64

// realClock is replaced by tests through Session options.
func realClock() int64 {
	return nowMillis()
}

// LeaseState tracks the most recently granted RSocket lease. A new LEASE frame
// replaces (rather than accumulates onto) the remaining request budget and TTL.
type LeaseState struct {
	mu        sync.Mutex
	enabled   bool
	granted   bool
	expiresAt int64
	requests  int64
	clock     Clock
}

// NewLeaseState creates lease bookkeeping using the supplied clock.
func NewLeaseState(clock Clock) *LeaseState {
	if clock == nil {
		clock = realClock
	}
	return &LeaseState{enabled: true, clock: clock}
}

// Enabled reports whether lease semantics are active.
func (l *LeaseState) Enabled() bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.enabled
}

// Grant records a newly received LEASE frame.
func (l *LeaseState) Grant(ttlMillis, requests uint32) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.enabled = true
	l.granted = true
	l.expiresAt = l.clock() + int64(ttlMillis)
	l.requests = int64(requests)
}

// Admit reserves one request slot. It fails when no lease exists, the lease is
// expired at the boundary (now >= expiry), or no request budget remains.
func (l *LeaseState) Admit() error {
	l.mu.Lock()
	defer l.mu.Unlock()
	if !l.enabled {
		return ErrLeaseNotEnabled
	}
	if !l.granted || l.clock() >= l.expiresAt {
		return ErrLeaseExpired
	}
	if l.requests <= 0 {
		return ErrLeaseExhausted
	}
	l.requests--
	return nil
}

// Remaining returns the remaining request budget, or zero if expired.
func (l *LeaseState) Remaining() int64 {
	l.mu.Lock()
	defer l.mu.Unlock()
	if !l.granted || l.clock() >= l.expiresAt {
		return 0
	}
	return l.requests
}

// ExpiresAt returns the absolute expiry timestamp in clock milliseconds.
func (l *LeaseState) ExpiresAt() int64 {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.expiresAt
}

// Reset discards any granted lease.
func (l *LeaseState) Reset() {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.granted = false
	l.expiresAt = 0
	l.requests = 0
}
