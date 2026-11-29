package hpa

import (
	"sync"
	"time"
)

// ManualClock is a deterministic virtual clock for controller tests.
type ManualClock struct {
	mu  sync.Mutex
	now time.Time
}

// NewManualClock creates a virtual clock at start.
func NewManualClock(start time.Time) *ManualClock {
	return &ManualClock{now: start}
}

// Now returns the current virtual time.
func (clock *ManualClock) Now() time.Time {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	return clock.now
}

// Set changes the current virtual time.
func (clock *ManualClock) Set(now time.Time) {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	clock.now = now
}

// Advance moves the current virtual time forward by delta.
func (clock *ManualClock) Advance(delta time.Duration) {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	clock.now = clock.now.Add(delta)
}

// VirtualClock is an alias for ManualClock.
type VirtualClock = ManualClock

// NewVirtualClock creates a deterministic virtual clock at start.
func NewVirtualClock(start time.Time) *VirtualClock {
	return NewManualClock(start)
}
