package tailsampling

import (
	"container/list"
	"sync"
	"time"
)

// Decision is the final tail-sampling verdict for one TraceID.
type Decision struct {
	// TraceID identifies the trace this verdict belongs to.
	TraceID string
	// Sampled is true when the trace must be forwarded to the sink.
	Sampled bool
	// Reason is one of the Reason* constants explaining the verdict.
	Reason string
	// Trigger is TriggerDecisionWait or TriggerMemoryPressure.
	Trigger string
	// Early is true when the verdict was forced by the memory hard cap before
	// the decisionWait window elapsed.
	Early bool
	// DecidedAt is the engine clock time at which the verdict was made.
	DecidedAt time.Time
	// SpanCount is the number of buffered spans evaluated.
	SpanCount int
	// Bytes is the accounted memory of the buffered trace.
	Bytes int64
}

const (
	// TriggerDecisionWait marks a verdict produced after decisionWait elapsed.
	TriggerDecisionWait = "decision_wait"
	// TriggerMemoryPressure marks an early verdict produced by memory eviction.
	TriggerMemoryPressure = "memory_pressure"

	// ReasonError: an error-status span was present (mandatory keep).
	ReasonError = "error_status"
	// ReasonLatency: end-to-end duration reached the P99 threshold (mandatory keep).
	ReasonLatency = "latency_p99_threshold"
	// ReasonAttribute: an attribute combination rule matched (mandatory keep).
	ReasonAttribute = "attribute_rule"
	// ReasonHashRatio: the deterministic TraceID hash selected the trace and a
	// rate token was available (probabilistic keep).
	ReasonHashRatio = "hash_ratio"
	// ReasonHashRatioMiss: the hash fraction did not select the trace (drop).
	ReasonHashRatioMiss = "hash_ratio_miss"
	// ReasonRateLimited: the hash selected the trace but the global quota had
	// no token (drop).
	ReasonRateLimited = "rate_limited"
)

type cacheEntry struct {
	decision Decision
	expireAt time.Time
}

// DecisionCache is a fixed-capacity, TTL-bounded FIFO cache of final decisions.
// Entries are inserted in decision order; once capacity is reached the oldest
// entry is evicted. Expired entries are removed lazily on Get and eagerly by
// PurgeExpired. The cache is safe for concurrent use.
type DecisionCache struct {
	mu          sync.Mutex
	clock       Clock
	capacity    int
	ttl         time.Duration
	items       map[string]*list.Element
	order       *list.List // front is the oldest entry
	hits        int64
	misses      int64
	evictions   int64
	expirations int64
}

// NewDecisionCache creates a cache holding at most capacity entries, each
// valid for ttl. Non-positive capacity/ttl fall back to 100000 / 5 minutes.
func NewDecisionCache(capacity int, ttl time.Duration, clock Clock) *DecisionCache {
	if capacity <= 0 {
		capacity = 100000
	}
	if ttl <= 0 {
		ttl = 5 * time.Minute
	}
	if clock == nil {
		clock = RealClock{}
	}
	return &DecisionCache{
		clock:    clock,
		capacity: capacity,
		ttl:      ttl,
		items:    make(map[string]*list.Element),
		order:    list.New(),
	}
}

// Put stores or replaces the decision for traceID and resets its TTL.
func (c *DecisionCache) Put(decision Decision) {
	c.mu.Lock()
	defer c.mu.Unlock()
	now := c.clock.Now()
	if elem, ok := c.items[decision.TraceID]; ok {
		entry := elem.Value.(*cacheEntry)
		entry.decision = decision
		entry.expireAt = now.Add(c.ttl)
		c.order.MoveToBack(elem)
		return
	}
	entry := &cacheEntry{decision: decision, expireAt: now.Add(c.ttl)}
	elem := c.order.PushBack(entry)
	c.items[decision.TraceID] = elem
	if c.order.Len() > c.capacity {
		oldest := c.order.Front()
		if oldest != nil {
			old := oldest.Value.(*cacheEntry)
			delete(c.items, old.decision.TraceID)
			c.order.Remove(oldest)
			c.evictions++
		}
	}
}

// Get returns the cached decision. A missing or expired entry yields false.
// Expired entries are removed and counted.
func (c *DecisionCache) Get(traceID string) (Decision, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	now := c.clock.Now()
	elem, ok := c.items[traceID]
	if !ok {
		c.misses++
		return Decision{}, false
	}
	entry := elem.Value.(*cacheEntry)
	if !now.Before(entry.expireAt) {
		delete(c.items, traceID)
		c.order.Remove(elem)
		c.expirations++
		c.misses++
		return Decision{}, false
	}
	c.hits++
	return entry.decision, true
}

// PurgeExpired removes every expired entry and returns the number removed.
func (c *DecisionCache) PurgeExpired(now time.Time) int {
	c.mu.Lock()
	defer c.mu.Unlock()
	removed := 0
	for elem := c.order.Front(); elem != nil; {
		next := elem.Next()
		entry := elem.Value.(*cacheEntry)
		if !now.Before(entry.expireAt) {
			delete(c.items, entry.decision.TraceID)
			c.order.Remove(elem)
			c.expirations++
			removed++
		}
		elem = next
	}
	return removed
}

// Len returns the number of entries currently held (including not-yet-purged
// expired entries until they are accessed or purged).
func (c *DecisionCache) Len() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.order.Len()
}

// CacheStats is a point-in-time snapshot of cache accounting.
type CacheStats struct {
	Size        int
	Capacity    int
	Hits        int64
	Misses      int64
	Evictions   int64
	Expirations int64
}

// Stats returns cache counters and current size.
func (c *DecisionCache) Stats() CacheStats {
	c.mu.Lock()
	defer c.mu.Unlock()
	return CacheStats{
		Size:        c.order.Len(),
		Capacity:    c.capacity,
		Hits:        c.hits,
		Misses:      c.misses,
		Evictions:   c.evictions,
		Expirations: c.expirations,
	}
}
