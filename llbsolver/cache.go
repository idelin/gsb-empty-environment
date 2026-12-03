package llbsolver

import "sync"

// CacheLevel identifies which stage of the two-level resolver produced a hit.
type CacheLevel int

const (
	// LevelFast is a hit on the recursive fast digest.
	LevelFast CacheLevel = iota + 1
	// LevelSlow is a hit produced by the asynchronous content checksum.
	LevelSlow
)

func (l CacheLevel) String() string {
	switch l {
	case LevelFast:
		return "fast"
	case LevelSlow:
		return "slow"
	default:
		return "unknown"
	}
}

// CacheKey is one link in the provenance chain of a resolved vertex.
type CacheKey struct {
	// Vertex is the vertex the record belongs to.
	Vertex *Vertex
	// Level reports the cache stage that satisfied the vertex.
	Level CacheLevel
	// Digest is the recursive fast key of the vertex.
	Digest string
	// SlowChecksum is present only for LevelSlow records.
	SlowChecksum string
}

// CacheRecord is a stored resolved output keyed by the vertex fast digest.
type CacheRecord struct {
	Digest string
	Output *Output
	Level  CacheLevel
}

// Cache is the concurrency-safe store shared by all solves of a Solver.
type Cache struct {
	mu      sync.RWMutex
	records map[string]CacheRecord
}

// NewCache creates an empty cache.
func NewCache() *Cache {
	return &Cache{records: make(map[string]CacheRecord)}
}

func (c *Cache) lookup(digest string) (CacheRecord, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	rec, ok := c.records[digest]
	return rec, ok
}

func (c *Cache) store(rec CacheRecord) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.records[rec.Digest] = rec
}

// Lookup returns the record stored under digest.
func (c *Cache) Lookup(digest string) (CacheRecord, bool) {
	return c.lookup(digest)
}

// Store inserts or replaces the record keyed by rec.Digest.
func (c *Cache) Store(rec CacheRecord) {
	c.store(rec)
}

// Len returns the number of stored records.
func (c *Cache) Len() int {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.records)
}
