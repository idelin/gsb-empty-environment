package usm

import (
	"crypto/sha256"
	"sync"
)

// ReplayCache is a bounded-defense exact-message replay guard. RFC 3414's
// primary replay control is the 150-second timeliness window; this cache also
// rejects an immediate byte-identical retransmission of an authenticated wire.
type ReplayCache struct {
	mu   sync.Mutex
	ttl  uint32
	seen map[[sha256.Size]byte]uint32
}

func NewReplayCache(ttlSeconds uint32) *ReplayCache {
	if ttlSeconds == 0 {
		ttlSeconds = TimeWindowSeconds
	}
	return &ReplayCache{
		ttl:  ttlSeconds,
		seen: make(map[[sha256.Size]byte]uint32),
	}
}

// CheckOrAdd returns true when fingerprint was already seen within the TTL.
func (c *ReplayCache) CheckOrAdd(fingerprint [sha256.Size]byte, nowSeconds uint32) bool {
	c.mu.Lock()
	defer c.mu.Unlock()

	for fingerprint, seenAt := range c.seen {
		if nowSeconds < seenAt || nowSeconds-seenAt >= c.ttl {
			delete(c.seen, fingerprint)
		}
	}
	if _, exists := c.seen[fingerprint]; exists {
		return true
	}
	c.seen[fingerprint] = nowSeconds
	return false
}

func (c *ReplayCache) Len() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.seen)
}

// Fingerprint returns the SHA-256 identity of a complete authenticated wire.
func Fingerprint(wire []byte) [sha256.Size]byte {
	return sha256.Sum256(wire)
}
