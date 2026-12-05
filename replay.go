package stirshaken

import (
	"fmt"
	"sync"
	"time"
)

// ReplayKey is the mandated replay-deduplication tuple
// (origid, orig.tn, iat) from the task specification.
type ReplayKey struct {
	OrigID string
	OrigTN string
	Iat    int64
}

// ReplayCache is a concurrency-safe replay cache with lazy expiry eviction.
// Entries are retained for TTL after first acceptance; a second presentation
// of the same tuple before expiry is rejected as a truncated replay.
type ReplayCache struct {
	mu   sync.Mutex
	ttl  time.Duration
	seen map[ReplayKey]time.Time // key -> expiry instant
}

// NewReplayCache creates a replay cache. ttl <= 0 defaults to 5 minutes;
// callers typically pass at least twice the freshness window.
func NewReplayCache(ttl time.Duration) *ReplayCache {
	if ttl <= 0 {
		ttl = 5 * time.Minute
	}
	return &ReplayCache{ttl: ttl, seen: make(map[ReplayKey]time.Time)}
}

// CheckAndAdd records key at now if it has not been seen (and not expired).
// It returns ErrReplay when the same key is still live. Expired entries are
// evicted lazily during the call.
func (c *ReplayCache) CheckAndAdd(key ReplayKey, now time.Time) error {
	if c == nil {
		return nil
	}
	c.mu.Lock()
	defer c.mu.Unlock()

	for k, exp := range c.seen {
		if !exp.After(now) {
			delete(c.seen, k)
		}
	}
	if exp, ok := c.seen[key]; ok && exp.After(now) {
		return fmt.Errorf("%w: origid=%q orig.tn=%s iat=%d", ErrReplay, key.OrigID, key.OrigTN, key.Iat)
	}
	c.seen[key] = now.Add(c.ttl)
	return nil
}

// Has reports whether key is currently live (without adding it).
func (c *ReplayCache) Has(key ReplayKey, now time.Time) bool {
	if c == nil {
		return false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	exp, ok := c.seen[key]
	return ok && exp.After(now)
}

// Purge removes all expired entries and returns the number removed.
func (c *ReplayCache) Purge(now time.Time) int {
	if c == nil {
		return 0
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	removed := 0
	for k, exp := range c.seen {
		if !exp.After(now) {
			delete(c.seen, k)
			removed++
		}
	}
	return removed
}

// Len returns the number of tracked keys (including not-yet-purged expired
// entries).
func (c *ReplayCache) Len() int {
	if c == nil {
		return 0
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.seen)
}
