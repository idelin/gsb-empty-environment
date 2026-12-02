package ripng

import (
	"net/netip"
	"sync"
	"time"
)

// Clock abstracts time acquisition and waiting so that protocol timers can
// be driven deterministically in tests. Production code uses RealClock;
// tests inject a VirtualClock and advance it manually.
type Clock interface {
	Now() time.Time
	Sleep(d time.Duration)
}

// RealClock drives the protocol with wall-clock time.
type RealClock struct{}

// Now returns the current wall-clock time.
func (RealClock) Now() time.Time { return time.Now() }

// Sleep blocks for d using wall-clock time.
func (RealClock) Sleep(d time.Duration) { time.Sleep(d) }

// VirtualClock is a manually advanced clock. All instances start at the
// same deterministic epoch unless Set is used. Sleep blocks until enough
// virtual time has been advanced, which makes timer-driven state machine
// tests fully deterministic without real waiting.
type VirtualClock struct {
	mu   sync.Mutex
	cond *sync.Cond
	now  time.Time
}

// VirtualEpoch is the fixed starting time of a default VirtualClock.
var VirtualEpoch = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)

// NewVirtualClock returns a VirtualClock positioned at VirtualEpoch.
func NewVirtualClock() *VirtualClock {
	c := &VirtualClock{now: VirtualEpoch}
	c.cond = sync.NewCond(&c.mu)
	return c
}

// Now returns the current virtual time.
func (c *VirtualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

// Set moves the clock to t. Time must never move backwards; earlier
// instants are ignored. Waiters whose deadline has passed are woken.
func (c *VirtualClock) Set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if t.After(c.now) {
		c.now = t
		c.cond.Broadcast()
	}
}

// Advance moves the clock forward by d and wakes any Sleep whose deadline
// has been reached.
func (c *VirtualClock) Advance(d time.Duration) {
	c.Set(c.now.Add(d))
}

// Sleep blocks until the virtual clock has advanced by at least d.
func (c *VirtualClock) Sleep(d time.Duration) {
	if d <= 0 {
		return
	}
	c.mu.Lock()
	deadline := c.now.Add(d)
	for c.now.Before(deadline) {
		c.cond.Wait()
	}
	c.mu.Unlock()
}

// isLinkLocalUnicast reports whether addr is an IPv6 link-local unicast
// address (fe80::/10). IPv4-mapped addresses are rejected.
func isLinkLocalUnicast(addr netip.Addr) bool {
	return addr.IsValid() && addr.Is6() && !addr.Is4In6() && addr.IsLinkLocalUnicast()
}
