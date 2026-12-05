package httpsig

import (
	"crypto/sha256"
	"encoding/hex"
	"sync"
	"time"
)

// DefaultMaxReplayEntries bounds the in-memory replay window. Gateways with
// multiple replicas should implement ReplayStore over a shared store
// (Redis, etc.) with the same CheckAndAdd/Purge semantics.
const DefaultMaxReplayEntries = 10000

// ReplayStore is the bounded anti-replay window. CheckAndAdd atomically
// records id with an expiry; it returns ErrReplay when id is already
// present and unexpired. Implementations must be safe for concurrent use.
type ReplayStore interface {
	CheckAndAdd(id string, expiresAt time.Time) error
	Purge(now time.Time)
	Len() int
}

type replayRecord struct {
	expiresAt time.Time
	sequence  uint64
}

// MemoryReplayStore is a concurrency-safe, bounded in-memory ReplayStore.
// Expired records are purged on insertion; when the capacity is reached the
// oldest records (by insertion sequence) are evicted, keeping memory bounded
// even under a flood of distinct replay keys.
type MemoryReplayStore struct {
	mu         sync.Mutex
	records    map[string]replayRecord
	nextSeq    uint64
	maxEntries int
	now        func() time.Time
}

// NewMemoryReplayStore creates a store capped at maxEntries (values <= 0
// select DefaultMaxReplayEntries).
func NewMemoryReplayStore(maxEntries int) *MemoryReplayStore {
	if maxEntries <= 0 {
		maxEntries = DefaultMaxReplayEntries
	}
	return &MemoryReplayStore{
		records:    make(map[string]replayRecord),
		maxEntries: maxEntries,
		now:        time.Now,
	}
}

// CheckAndAdd implements ReplayStore.
func (s *MemoryReplayStore) CheckAndAdd(id string, expiresAt time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.now()

	if record, ok := s.records[id]; ok && record.expiresAt.After(now) {
		return ErrReplay
	}

	if len(s.records) >= s.maxEntries {
		s.purgeExpiredLocked(now)
	}
	if len(s.records) >= s.maxEntries {
		s.evictOldestLocked(len(s.records) - s.maxEntries + 1)
	}

	s.nextSeq++
	s.records[id] = replayRecord{expiresAt: expiresAt, sequence: s.nextSeq}
	return nil
}

// Purge removes all expired records.
func (s *MemoryReplayStore) Purge(now time.Time) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.purgeExpiredLocked(now)
}

// Len returns the number of currently tracked records (including not-yet
// purged expired ones).
func (s *MemoryReplayStore) Len() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.records)
}

func (s *MemoryReplayStore) purgeExpiredLocked(now time.Time) {
	for id, record := range s.records {
		if !record.expiresAt.After(now) {
			delete(s.records, id)
		}
	}
}

// evictOldestLocked removes up to count records with the smallest insertion
// sequence. The caller holds s.mu.
func (s *MemoryReplayStore) evictOldestLocked(count int) {
	for removed := 0; removed < count && len(s.records) > 0; removed++ {
		var oldestID string
		var oldestSeq uint64 = ^uint64(0)
		for id, record := range s.records {
			if record.sequence < oldestSeq {
				oldestSeq = record.sequence
				oldestID = id
			}
		}
		delete(s.records, oldestID)
	}
}

// ReplayIdentity derives the bounded-window key for a verified signature.
// When the signature carries a nonce the identity is the tuple
// (keyid, nonce, tag); otherwise it is keyid plus the SHA-256 fingerprint
// of the raw signature bytes.
func ReplayIdentity(keyID, nonce, tag string, signature []byte) string {
	if nonce != "" {
		return "tuple\x00" + keyID + "\x00" + nonce + "\x00" + tag
	}
	digest := sha256.Sum256(signature)
	return "fingerprint\x00" + keyID + "\x00" + hex.EncodeToString(digest[:])
}
