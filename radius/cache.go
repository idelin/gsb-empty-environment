package radius

import (
	"crypto/sha256"
	"net"
	"sync"
	"time"
)

// DefaultReplayTTL is the short duplicate-request window used when no
// explicit TTL is supplied.
const DefaultReplayTTL = 60 * time.Second

// Key indexes a request by client IP and one-byte RADIUS Identifier.
type Key struct {
	ClientIP   string
	Identifier uint8
}

// NewKey normalizes clientIP and builds a cache key. Accepts either a bare
// IP address or a host:port UDP peer address; only the IP is retained.
func NewKey(clientIP string, identifier uint8) Key {
	return Key{ClientIP: NormalizeClientIP(clientIP), Identifier: identifier}
}

// KeyFromUDPAddr builds a key from a UDP peer address.
func KeyFromUDPAddr(address *net.UDPAddr, identifier uint8) Key {
	if address == nil || address.IP == nil {
		return Key{ClientIP: "", Identifier: identifier}
	}
	return Key{ClientIP: address.IP.String(), Identifier: identifier}
}

// NormalizeClientIP strips a UDP port and canonicalizes an IP literal.
func NormalizeClientIP(clientIP string) string {
	if host, _, err := net.SplitHostPort(clientIP); err == nil {
		clientIP = host
	}
	if ip := net.ParseIP(clientIP); ip != nil {
		return ip.String()
	}
	return clientIP
}

type cacheEntry struct {
	response         []byte
	requestDigest    [sha256.Size]byte
	hasRequestDigest bool
	expiresAt        time.Time
}

// ReplayCache is a concurrency-safe short-TTL deduplication cache keyed by
// (ClientIP, Identifier). Expired entries are removed lazily and by
// PurgeExpired.
type ReplayCache struct {
	mu      sync.RWMutex
	ttl     time.Duration
	now     func() time.Time
	entries map[Key]*cacheEntry
}

// DedupCache is an alias for ReplayCache.
type DedupCache = ReplayCache

// Deduplicator is another alias for ReplayCache.
type Deduplicator = ReplayCache

// NewReplayCache creates a cache with the supplied TTL. A non-positive TTL
// selects DefaultReplayTTL.
func NewReplayCache(ttl time.Duration) *ReplayCache {
	return NewReplayCacheWithClock(ttl, nil)
}

// NewReplayCacheWithClock creates a cache with an injectable clock, mainly
// for deterministic TTL tests.
func NewReplayCacheWithClock(ttl time.Duration, now func() time.Time) *ReplayCache {
	if ttl <= 0 {
		ttl = DefaultReplayTTL
	}
	if now == nil {
		now = time.Now
	}
	return &ReplayCache{
		ttl:     ttl,
		now:     now,
		entries: make(map[Key]*cacheEntry),
	}
}

// NewDedupCache is an alias constructor for NewReplayCache.
func NewDedupCache(ttl time.Duration) *ReplayCache { return NewReplayCache(ttl) }

// NewDeduplicator is an alias constructor for NewReplayCache.
func NewDeduplicator(ttl time.Duration) *ReplayCache { return NewReplayCache(ttl) }

// TTL returns the configured time-to-live.
func (c *ReplayCache) TTL() time.Duration {
	if c == nil {
		return 0
	}
	return c.ttl
}

// Check returns a cached idempotent response for clientIP/identifier when
// an unexpired entry exists. The returned slice is a copy.
func (c *ReplayCache) Check(clientIP string, identifier uint8) ([]byte, bool) {
	return c.Get(NewKey(clientIP, identifier))
}

// Store records a response for clientIP/identifier. The response is copied.
func (c *ReplayCache) Store(clientIP string, identifier uint8, response []byte) {
	c.Set(NewKey(clientIP, identifier), response)
}

// Get returns the cached response for key. Expired entries are deleted.
func (c *ReplayCache) Get(key Key) ([]byte, bool) {
	if c == nil {
		return nil, false
	}
	now := c.now()
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.entries[key]
	if !ok {
		return nil, false
	}
	if !now.Before(entry.expiresAt) {
		delete(c.entries, key)
		return nil, false
	}
	return append([]byte(nil), entry.response...), true
}

// Set stores a response under key without binding it to a request digest.
func (c *ReplayCache) Set(key Key, response []byte) {
	if c == nil {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.entries[key] = &cacheEntry{
		response:  append([]byte(nil), response...),
		expiresAt: c.now().Add(c.ttl),
	}
}

// Lookup returns a cached response only when the entry is unexpired and,
// if it was stored with Remember/StoreRequest, the exact request bytes
// match. This prevents a reused Identifier with different content from
// replaying an unrelated idempotent answer.
func (c *ReplayCache) Lookup(key Key, request []byte) ([]byte, bool) {
	if c == nil {
		return nil, false
	}
	now := c.now()
	c.mu.Lock()
	defer c.mu.Unlock()
	entry, ok := c.entries[key]
	if !ok {
		return nil, false
	}
	if !now.Before(entry.expiresAt) {
		delete(c.entries, key)
		return nil, false
	}
	if entry.hasRequestDigest {
		digest := sha256.Sum256(request)
		if digest != entry.requestDigest {
			return nil, false
		}
	}
	return append([]byte(nil), entry.response...), true
}

// CheckRequest is Lookup using the (ClientIP, Identifier) convenience key.
func (c *ReplayCache) CheckRequest(clientIP string, identifier uint8, request []byte) ([]byte, bool) {
	return c.Lookup(NewKey(clientIP, identifier), request)
}

// Remember stores a response and binds it to the exact request bytes.
func (c *ReplayCache) Remember(key Key, request, response []byte) {
	if c == nil {
		return
	}
	digest := sha256.Sum256(request)
	c.mu.Lock()
	defer c.mu.Unlock()
	c.entries[key] = &cacheEntry{
		response:         append([]byte(nil), response...),
		requestDigest:    digest,
		hasRequestDigest: true,
		expiresAt:        c.now().Add(c.ttl),
	}
}

// StoreRequest is the clientIP/identifier convenience form of Remember.
func (c *ReplayCache) StoreRequest(clientIP string, identifier uint8, request, response []byte) {
	c.Remember(NewKey(clientIP, identifier), request, response)
}

// Handle implements the dedup flow: return a cached matching response on a
// replay, otherwise invoke process and cache its successful response.
func (c *ReplayCache) Handle(clientIP string, identifier uint8, request []byte, process func([]byte) ([]byte, error)) ([]byte, bool, error) {
	if c == nil {
		return nil, false, ErrNilCache
	}
	key := NewKey(clientIP, identifier)
	if cached, ok := c.Lookup(key, request); ok {
		return cached, true, nil
	}
	response, err := process(request)
	if err != nil {
		return nil, false, err
	}
	c.Remember(key, request, response)
	return append([]byte(nil), response...), false, nil
}

// Delete removes one key.
func (c *ReplayCache) Delete(key Key) {
	if c == nil {
		return
	}
	c.mu.Lock()
	delete(c.entries, key)
	c.mu.Unlock()
}

// DeleteClient removes all entries for one client IP.
func (c *ReplayCache) DeleteClient(clientIP string) {
	if c == nil {
		return
	}
	normalized := NormalizeClientIP(clientIP)
	c.mu.Lock()
	defer c.mu.Unlock()
	for key := range c.entries {
		if key.ClientIP == normalized {
			delete(c.entries, key)
		}
	}
}

// PurgeExpired deletes all expired entries and returns the number removed.
func (c *ReplayCache) PurgeExpired() int {
	if c == nil {
		return 0
	}
	now := c.now()
	removed := 0
	c.mu.Lock()
	defer c.mu.Unlock()
	for key, entry := range c.entries {
		if !now.Before(entry.expiresAt) {
			delete(c.entries, key)
			removed++
		}
	}
	return removed
}

// Len returns the number of map entries, including not-yet-purged expired
// entries. Call PurgeExpired for the active count.
func (c *ReplayCache) Len() int {
	if c == nil {
		return 0
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.entries)
}

// ActiveLen purges expired entries and returns the remaining count.
func (c *ReplayCache) ActiveLen() int {
	c.PurgeExpired()
	return c.Len()
}

// ErrNilCache is returned by Handle on a nil cache.
var ErrNilCache = &cacheError{message: "radius: nil replay cache"}

type cacheError struct{ message string }

func (e *cacheError) Error() string { return e.message }
