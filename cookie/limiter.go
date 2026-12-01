package cookie

// Per-source-IP token bucket rate limiter for Cookie Reply flooding
// protection, plus the handshake-queue watermark gate that switches the
// control plane into under-load mode.

import (
	"net"
	"sync"
	"time"
)

// IPLimiterConfig tunes the per-source-IP Cookie Reply token bucket.
type IPLimiterConfig struct {
	// RatePerSecond is the sustained reply rate per source IP.
	RatePerSecond float64
	// Burst is the maximum accumulated tokens (initial allowance).
	Burst float64
	// Now is the time source; defaults to time.Now.
	Now Clock
}

type tokenBucket struct {
	tokens float64
	last   time.Time
}

// IPLimiter enforces an independent token bucket per source IP. All buckets
// are guarded by a single mutex; the arithmetic is trivial so contention is
// negligible relative to packet processing. Safe for concurrent use.
type IPLimiter struct {
	mu      sync.Mutex
	rate    float64
	burst   float64
	now     Clock
	buckets map[string]*tokenBucket
}

// NewIPLimiter creates a limiter with the given configuration and defaults.
func NewIPLimiter(cfg IPLimiterConfig) *IPLimiter {
	if cfg.RatePerSecond <= 0 {
		cfg.RatePerSecond = 20
	}
	if cfg.Burst <= 0 {
		cfg.Burst = cfg.RatePerSecond
	}
	if cfg.Now == nil {
		cfg.Now = time.Now
	}
	return &IPLimiter{
		rate:    cfg.RatePerSecond,
		burst:   cfg.Burst,
		now:     cfg.Now,
		buckets: make(map[string]*tokenBucket),
	}
}

// Allow consumes one token for ip, refilling the bucket according to elapsed
// time. It returns false when the bucket is empty (the Cookie Reply must be
// suppressed).
func (l *IPLimiter) Allow(ip net.IP) bool {
	if ip == nil {
		return false
	}
	key := ip.String()
	now := l.now()

	l.mu.Lock()
	defer l.mu.Unlock()

	bucket := l.buckets[key]
	if bucket == nil {
		bucket = &tokenBucket{tokens: l.burst, last: now}
		l.buckets[key] = bucket
	}
	if elapsed := now.Sub(bucket.last).Seconds(); elapsed > 0 {
		bucket.tokens += elapsed * l.rate
		if bucket.tokens > l.burst {
			bucket.tokens = l.burst
		}
		bucket.last = now
	}
	if bucket.tokens >= 1 {
		bucket.tokens -= 1
		return true
	}
	return false
}

// BucketCount returns the number of tracked source IPs.
func (l *IPLimiter) BucketCount() int {
	l.mu.Lock()
	defer l.mu.Unlock()
	return len(l.buckets)
}

// Prune removes buckets whose last activity is at least idle old. It is meant
// to be called periodically to bound map growth from spoofed source IPs.
func (l *IPLimiter) Prune(idle time.Duration) int {
	now := l.now()
	l.mu.Lock()
	defer l.mu.Unlock()
	removed := 0
	for key, bucket := range l.buckets {
		if now.Sub(bucket.last) >= idle {
			delete(l.buckets, key)
			removed++
		}
	}
	return removed
}

// LoadGate is the handshake-queue watermark sensor. The control plane enters
// under-load mode when queue depth reaches HighWatermark and leaves it only
// when depth falls to ExitWatermark (hysteresis prevents flapping).
type LoadGate struct {
	mu          sync.Mutex
	depth       int64
	high        int64
	low         int64
	underLoad   bool
	transitions uint64
}

// NewLoadGate creates a gate with a single watermark: under-load switches on
// at depth >= high and off at depth < high.
func NewLoadGate(highWatermark int64) *LoadGate {
	if highWatermark <= 0 {
		highWatermark = 1024
	}
	return &LoadGate{high: highWatermark, low: highWatermark}
}

// NewLoadGateHysteresis creates a gate with distinct enter/exit watermarks.
// Enter requires depth >= high; exit requires depth <= low. low must be
// <= high.
func NewLoadGateHysteresis(high, low int64) *LoadGate {
	if high <= 0 {
		high = 1024
	}
	if low < 0 || low > high {
		low = high
	}
	return &LoadGate{high: high, low: low}
}

// UpdateDepth sets the current handshake queue depth and updates the mode with
// hysteresis.
func (g *LoadGate) UpdateDepth(depth int64) {
	g.mu.Lock()
	defer g.mu.Unlock()
	g.depth = depth
	if !g.underLoad && depth >= g.high {
		g.underLoad = true
		g.transitions++
	} else if g.underLoad && depth <= g.low {
		g.underLoad = false
		g.transitions++
	}
}

// AddDepth adjusts the queue depth by delta (positive enqueue, negative
// dequeue) and re-evaluates the mode.
func (g *LoadGate) AddDepth(delta int64) int64 {
	g.mu.Lock()
	defer g.mu.Unlock()
	g.depth += delta
	if g.depth < 0 {
		g.depth = 0
	}
	if !g.underLoad && g.depth >= g.high {
		g.underLoad = true
		g.transitions++
	} else if g.underLoad && g.depth <= g.low {
		g.underLoad = false
		g.transitions++
	}
	return g.depth
}

// UnderLoad reports whether the gate is currently in under-load mode.
func (g *LoadGate) UnderLoad() bool {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.underLoad
}

// Depth returns the last reported queue depth.
func (g *LoadGate) Depth() int64 {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.depth
}

// Transitions returns the number of mode switches (tests/observability).
func (g *LoadGate) Transitions() uint64 {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.transitions
}
