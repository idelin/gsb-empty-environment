package spanner

import "sync"

// Interval is a TrueTime uncertainty interval: the true absolute time is
// guaranteed to lie within [Earliest, Latest].
type Interval struct {
	Earliest int64
	Latest   int64
}

// Clock is the TrueTime abstraction used by shards and the coordinator.
type Clock interface {
	// Now returns the current uncertainty interval.
	Now() Interval
	// WaitUntil blocks until Now().Earliest > ts. It is the primitive
	// behind Commit Wait.
	WaitUntil(ts int64)
}

// VirtualClock is an injectable, deterministic Clock. Its absolute time only
// moves when Advance is called, and the uncertainty half-width can be changed
// at runtime to emulate unsynchronized clocks.
type VirtualClock struct {
	mu   sync.Mutex
	cond sync.Cond
	now  int64
	unc  int64
	cbs  []func()
}

// NewVirtualClock creates a clock starting at absolute time `start` with the
// given uncertainty half-width: Now() == [now-uncertainty, now+uncertainty].
func NewVirtualClock(start, uncertainty int64) *VirtualClock {
	c := &VirtualClock{now: start, unc: uncertainty}
	c.cond.L = &c.mu
	return c
}

// Now implements Clock.
func (c *VirtualClock) Now() Interval {
	c.mu.Lock()
	defer c.mu.Unlock()
	return Interval{Earliest: c.now - c.unc, Latest: c.now + c.unc}
}

// WaitUntil implements Clock: it blocks until Now().Earliest > ts.
func (c *VirtualClock) WaitUntil(ts int64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	for c.now-c.unc <= ts {
		c.cond.Wait()
	}
}

// Advance moves absolute time forward by d and wakes WaitUntil waiters and
// OnAdvance listeners (e.g. shards recomputing t_safe).
func (c *VirtualClock) Advance(d int64) {
	c.mu.Lock()
	c.now += d
	c.cond.Broadcast()
	cbs := append([]func(){}, c.cbs...)
	c.mu.Unlock()
	// Invoke listeners after releasing the clock mutex to keep the lock
	// order one-directional (shard.mu -> clock.mu).
	for _, f := range cbs {
		f()
	}
}

// SetUncertainty changes the uncertainty half-width, emulating clock sync
// degradation or improvement.
func (c *VirtualClock) SetUncertainty(uncertainty int64) {
	c.mu.Lock()
	c.unc = uncertainty
	c.cond.Broadcast()
	cbs := append([]func(){}, c.cbs...)
	c.mu.Unlock()
	for _, f := range cbs {
		f()
	}
}

// OnAdvance registers a listener invoked (without the clock lock held) every
// time the clock advances. Shards use it to wake blocked snapshot readers.
func (c *VirtualClock) OnAdvance(f func()) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.cbs = append(c.cbs, f)
}
