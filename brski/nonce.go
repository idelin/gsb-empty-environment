package brski

import (
	"fmt"
	"sync"
)

// NonceStore provides atomic single-use consumption of bootstrap nonces.
// Implementations must be safe for concurrent use. A shared store (for
// example backed by Redis) lets a multi-instance host enforce replay
// protection across processes.
type NonceStore interface {
	// Consume records nonce as consumed. It returns an error wrapping
	// ErrNonceReplay when the same nonce has already been consumed.
	Consume(nonce []byte) error
}

// MemoryNonceStore is an in-process NonceStore. It is safe for concurrent
// use and is the default store used by Verifier.
type MemoryNonceStore struct {
	mu   sync.Mutex
	used map[string]struct{}
}

// NewMemoryNonceStore creates an empty in-memory nonce store.
func NewMemoryNonceStore() *MemoryNonceStore {
	return &MemoryNonceStore{used: make(map[string]struct{})}
}

// Consume atomically marks nonce as used or reports a replay.
func (s *MemoryNonceStore) Consume(nonce []byte) error {
	if s == nil {
		return fmt.Errorf("%w: nil nonce store", ErrInvalidRequest)
	}
	key := string(nonce)

	s.mu.Lock()
	defer s.mu.Unlock()
	if _, alreadyUsed := s.used[key]; alreadyUsed {
		return fmt.Errorf("%w: nonce value has already been consumed", ErrNonceReplay)
	}
	s.used[key] = struct{}{}
	return nil
}

// Len returns the number of consumed nonces (mainly for tests/observability).
func (s *MemoryNonceStore) Len() int {
	if s == nil {
		return 0
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.used)
}

// Reset forgets all consumed nonces (mainly for tests).
func (s *MemoryNonceStore) Reset() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.used = make(map[string]struct{})
}
